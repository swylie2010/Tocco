cmake_minimum_required(VERSION 3.20)
project(Tocco LANGUAGES C CXX)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Require C++20 for lock-free alignment and modern language primitives
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(JUCE_PLUGINHOST_VST3=1 JUCE_USE_MP3AUDIOFORMAT=1)

option(ENABLE_ASAN "Enable Address Sanitizer" OFF)
if (ENABLE_ASAN)
    if (MSVC)
        set(CMAKE_MSVC_ASAN ON)
        add_compile_options(/Zi)
        add_compile_definitions(_DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

# R25 sitting 1, rule 1. This used to default OFF, which meant the real-time
# guarantee was compiled out of the build Sowily actually runs: a guarantee about
# a build nobody ships. It defaults ON.
#
# The second clause is here because `option()` cannot fix a build directory that
# was configured before this line changed -- CMake keeps the old OFF in its cache
# and says nothing. Turning that silence into a message is the whole point: the
# failure this milestone is repairing was a switch being off while everyone
# believed it was on. A build that genuinely wants it off must say so out loud.
option(TOCCO_RT_VERIFY "Enable Real-Time Tripwire verification in Release builds" ON)
option(TOCCO_ALLOW_RT_VERIFY_OFF "Permit configuring with real-time verification disabled" OFF)
if (TOCCO_RT_VERIFY)
    add_compile_definitions(TOCCO_RT_VERIFY=1)
elseif (NOT TOCCO_ALLOW_RT_VERIFY_OFF)
    message(FATAL_ERROR
        "TOCCO_RT_VERIFY is OFF, so this build cannot detect an allocation, a lock or a "
        "file operation on the audio thread. If this is a stale build directory, reconfigure "
        "with -DTOCCO_RT_VERIFY=ON (or delete the CMake cache). If you really mean to build "
        "without the tripwire, pass -DTOCCO_ALLOW_RT_VERIFY_OFF=ON and say why.")
endif()


# Enable FetchContent
include(FetchContent)

# 1. Fetch JUCE 9 (AGPL v3 or commercial framework)
# We set examples/extras to OFF to drastically reduce build/fetch time.
set(JUCE_BUILD_EXAMPLES OFF CACHE INTERNAL "")
set(JUCE_BUILD_EXTRAS OFF CACHE INTERNAL "")
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG f8f8864172464b9adf9eba6101e1f784838d1597
)
FetchContent_MakeAvailable(JUCE)
# Build linked JUCE targets, but do not ship its developer SDK with the app.
set_property(DIRECTORY "${juce_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL YES)

# 1a. Local JUCE patch: ClearType text rendering on Windows.
#
# JUCE hardcodes D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE for its Direct2D context.
# Next to native Windows text that reads soft and blurry -- Sowily described it as
# "like a bad picture of the original". Flipping it to CLEARTYPE restores the
# subpixel rendering every other Windows app uses.
#
# THIS PATCH HAS SILENTLY REVERTED ONCE BEFORE. It was applied in July against
# juce_Direct2DResources_windows.cpp; a later JUCE version deleted that file and
# moved the setting here, so the string replace matched nothing, reported success
# and quietly did nothing while all lettering went soft again. That is why the
# block below FAILS THE BUILD when it cannot find what it expects: a JUCE upgrade
# that moves this line must break loudly, not degrade the text behind our backs.
if (WIN32)
    set(_juce_d2d "${juce_SOURCE_DIR}/modules/juce_graphics/native/juce_DirectX_windows.cpp")
    if (NOT EXISTS "${_juce_d2d}")
        message(FATAL_ERROR
            "ClearType patch: expected JUCE file not found:\n  ${_juce_d2d}\n"
            "JUCE has been restructured. Find where D2D1_TEXT_ANTIALIAS_MODE is set "
            "and update this block, or Tocco's text will render soft.")
    endif()

    file(READ "${_juce_d2d}" _d2d_src)
    string(FIND "${_d2d_src}" "D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE" _has_cleartype)
    string(FIND "${_d2d_src}" "D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE" _has_grayscale)

    if (_has_cleartype GREATER -1)
        message(STATUS "ClearType patch: already applied.")
    elseif (_has_grayscale GREATER -1)
        string(REPLACE "D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE"
                       "D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE" _d2d_src "${_d2d_src}")
        file(WRITE "${_juce_d2d}" "${_d2d_src}")
        message(STATUS "ClearType patch: applied to juce_DirectX_windows.cpp.")
    else()
        message(FATAL_ERROR
            "ClearType patch: neither GRAYSCALE nor CLEARTYPE found in\n  ${_juce_d2d}\n"
            "JUCE changed how it sets text antialiasing. Update this block rather "
            "than removing it -- silently skipping is how this reverted last time.")
    endif()
endif()

# Every fetched library is linked static, as it always was before whisper.cpp arrived. Stated
# here, once, for the whole project: whisper.cpp's own option() once stored "shared = ON" in
# the cache, a later configure built Catch2 as Catch2.dll, and unit_tests.exe then would not
# start (STATUS_DLL_NOT_FOUND). FORCE so an old cache entry cannot win. (Verovio asks for its
# DLL by name, so this does not touch it.)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Tocco links every fetched library static" FORCE)

# 2. Fetch Catch2 v3.4.0 (Modern C++ Test Framework)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG f90e8f50a6e76e3492ee9aadfe1014677c4807d2
)
FetchContent_MakeAvailable(Catch2)
set_property(DIRECTORY "${catch2_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL YES)

# 2b. Hearing H2: whisper.cpp v1.9.5 (MIT), the offline speech reader, pinned by commit.
# Sowily, 2026-11-07: "sure, let's proceed with whisper for now." It is linked ONLY into
# ToccoWordsWorker, a separate helper program, so its minutes of full CPU and its memory stay
# out of the song window. Built static, and for any x86-64 CPU with AVX2 (GGML_NATIVE OFF):
# a "native" build would use this computer's newest instructions and could crash on another.
set(WHISPER_BUILD_TESTS OFF CACHE INTERNAL "")
set(WHISPER_BUILD_EXAMPLES OFF CACHE INTERNAL "")
set(WHISPER_BUILD_SERVER OFF CACHE INTERNAL "")
set(GGML_NATIVE OFF CACHE INTERNAL "")
set(GGML_AVX ON CACHE INTERNAL "")
set(GGML_AVX2 ON CACHE INTERNAL "")
set(GGML_FMA ON CACHE INTERNAL "")
set(GGML_F16C ON CACHE INTERNAL "")
FetchContent_Declare(
    whisper
    GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
    GIT_TAG d1be6fde11ac6e0407606b4e42fe72d34add8037   # v1.9.5
)
FetchContent_MakeAvailable(whisper)
set_property(DIRECTORY "${whisper_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL YES)

# 2a. Vendor Verovio (in-app sheet music engraving engine under LGPL)
set(BUILD_AS_LIBRARY ON CACHE BOOL "Build Verovio as library" FORCE)
set(NO_DARMS_SUPPORT ON CACHE BOOL "Disable DARMS support" FORCE)
set(NO_PAE_SUPPORT ON CACHE BOOL "Disable Plaine & Easie support" FORCE)
set(NO_ABC_SUPPORT ON CACHE BOOL "Disable ABC support" FORCE)
set(NO_GABC_SUPPORT ON CACHE BOOL "Disable GABC support" FORCE)
set(NO_HUMDRUM_SUPPORT ON CACHE BOOL "Disable Humdrum support" FORCE)
set(NO_MXL_SUPPORT ON CACHE BOOL "Disable compressed MusicXML support" FORCE)
set(NO_RUNTIME ON CACHE BOOL "Disable runtime clock support" FORCE)

# Ensure CMake exports all symbols from the shared library on Windows
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)

# Add Verovio's cmake subdirectory
add_subdirectory(thirdparty/verovio/cmake EXCLUDE_FROM_ALL)

# Enable CTest integration
enable_testing()

# 3. musique_core: Main static library for state and engine components.
#
# Built ONCE. The fake plugins the tests need ("Mock Synth", "Mock Bomb", "Mock
# Crash") are no longer selected by a compile-time define inside this library --
# they live behind the MockPluginSupport seam, and each executable links either
# the disabled or the testing implementation of it.
#
# History worth keeping: TOCCO_TESTING was once defined unconditionally and
# PUBLIC here, so the shipped app inherited it and every user would have found
# "Mock Bomb" in their plugin list. The first fix built this library twice, which
# worked but tripled CI (38 -> 111 minutes). Moving the choice to link time keeps
# the shipped binary just as clean for one small object file instead.
set(TOCCO_CORE_SOURCES
    src/common/AppPaths.cpp
    src/common/InstanceLock.cpp
    src/engine/AudioEngine.cpp
    src/engine/AudioEngineLiveArp.cpp
    src/engine/AudioEngineFader.cpp
    src/common/SfzDocument.cpp
    src/engine/SfzRegionSettings.cpp
    src/engine/ClapPluginFormat.cpp
    src/engine/ClapHost.cpp
    src/engine/PluginScan.cpp
    src/engine/JobQueue.cpp
    src/engine/ScoreExport.cpp
    src/engine/PreviewOwner.cpp
    src/engine/AuditionFile.cpp
    src/engine/ResourceReport.cpp
    src/engine/ResourceHealth.cpp
    src/engine/AudioDeviceSettings.cpp
    src/engine/MediaStream.cpp
    src/engine/SharedMediaShelf.cpp
    src/engine/DiskRender.cpp
    src/engine/MediaAdmission.cpp
    src/engine/InstrumentAudition.cpp
    src/engine/LoopAudition.cpp
    src/engine/PitchAnalyzer.cpp
    src/state/PitchTakeJobs.cpp
    src/state/WordsReading.cpp
    src/state/HeardSheet.cpp
    src/state/MusicalIdeas.cpp
    src/state/MusicalIdeasStarter.cpp
    src/state/IdeaSpotting.cpp
    src/state/IdeaFromCorrection.cpp
    src/state/FitChecks.cpp
    src/engine/Tuner.cpp
    src/engine/RecordFileWriter.cpp
    src/engine/TimingRenderer.cpp
    src/engine/TransientDetector.cpp
    src/engine/TimingAnalysisJobs.cpp
    src/engine/AudioMeasurements.cpp
    src/engine/AssetInspector.cpp
    src/engine/LoopContentDetector.cpp
    src/engine/RecordingTempo.cpp
    src/engine/LoopPackVerifier.cpp
    src/engine/RealtimeSelfTest.cpp
    src/engine/LoudnessMeter.cpp
    src/engine/OfflineRenderService.cpp
    src/engine/SongAnalyzer.cpp
    src/engine/StemSeparator.cpp
    src/state/UndoStack.cpp
    src/state/StalenessEvaluator.cpp
    src/state/PathUtils.cpp
    src/state/UserPatches.cpp
    src/state/GuitarRigs.cpp
    src/state/PatchControls.cpp
    src/state/GeneratedAudioCleanup.cpp
    src/state/ProjectPersistence.cpp
    src/state/ProjectVersions.cpp
    src/state/VersionCommands.cpp
    src/state/LibraryPack.cpp
    src/state/CreateLoop.cpp
    src/state/VersionCompare.cpp
    src/state/VersionReview.cpp
    src/state/SessionState.cpp
    src/state/DestinationRegistry.cpp
    src/state/SongCard.cpp
    src/state/SongFeel.cpp
    src/state/MovieServiceProxy.cpp
    src/practice/LessonService.cpp
    src/practice/PracticeFeedback.cpp
    src/remote/RemoteService.cpp
    src/state/MovieJobs.cpp
    src/state/PublishService.cpp
    src/state/ProjectArchive.cpp
    src/engine/ExportEncoders.cpp
    src/state/TakeRecovery.cpp
    src/agent/ValueRules.cpp
    src/agent/DialogControl.cpp
    src/ui/SpeechReaderInstall.cpp
    src/ui/RecordingWordsWindow.cpp
    src/ui/HeardSheetWindow.cpp
    src/ui/MusicalIdeasWindow.cpp
    src/ui/IdeasHeardWindow.cpp
    src/ui/FitCheckWindow.cpp
    src/agent/McpServer.cpp
    src/agent/AiConnections.cpp
    src/agent/FocusedMusicalContext.cpp
    src/agent/CollaborationProposals.cpp
    src/agent/CollaborationHistory.cpp
    src/agent/CollaborationComparisons.cpp
    src/agent/CollaborationFingerprint.cpp
    src/agent/CollaborationPreview.cpp
    src/agent/MusicalOptions.cpp
    src/theory/MusicalOperations.cpp
    src/theory/VoicingOperation.cpp
    src/theory/RhythmOperation.cpp
    src/theory/TuningOperation.cpp
    src/theory/MelodyTurnOperation.cpp
    src/theory/PackRecipe.cpp
    src/packs/StylePack.cpp
    src/packs/StylePackStore.cpp
    src/agent/GuestServiceClient.cpp
    src/agent/SongSwitch.cpp
    src/agent/ServiceRegistry.cpp
    src/ui/MainComponentMovie.cpp
    src/ui/MainComponentLesson.cpp
    src/ui/MainComponentRemote.cpp
    src/ui/LessonPanel.cpp
    src/ui/RemotePanel.cpp
    src/ui/MoviePanel.cpp
    src/ui/MainComponent.cpp
    src/ui/CollaborationPanel.cpp
    src/ui/ExploreOptionsPanel.cpp
    src/ui/InstrumentFinderPanel.cpp
    src/ui/StylePacksPanel.cpp
    src/ui/RecordSetupPanel.cpp
    src/ui/ControlHarness.cpp
    src/ui/ControlWorkflows.cpp
    src/ui/ControlCheckProcess.cpp
    src/ui/AppMenuBarModel.cpp
    src/ui/ConnectAiWindow.cpp
    src/ui/PianoRollEditor.cpp
    src/ui/LoopBrowserPanel.cpp
    src/ui/MixerPanel.cpp
    src/ui/DrummerControls.cpp
    src/ui/SoundControlsBlock.cpp
    src/ui/MainComponentSoundControls.cpp
    src/ui/MainComponentRig.cpp
    src/ui/RigEditorPanel.cpp
    src/ui/MainComponentMixGestures.cpp
    src/ui/MainComponentAutomation.cpp
    src/ui/ChannelStrip.cpp
    src/ui/ConsoleView.cpp
    src/ui/TrackHeaderComponent.cpp
    src/ui/InsertSlotListComponent.cpp
    src/ui/MetalLookAndFeel.cpp
    src/ui/LcdDisplay.cpp
    src/ui/MetalStatusBar.cpp
    src/ui/KeyboardComponent.cpp
    src/ui/ScoreView.cpp
    src/state/ScoreNotation.cpp
    src/ui/PitchEditorComponent.cpp
    src/ui/TimingEditorComponent.cpp
    src/ui/DistributeLyricsDialog.cpp
    src/ui/ListenPanel.cpp
    src/ui/TempoLaneComponent.cpp
    src/ui/TimeSignatureStripComponent.cpp
    src/common/RealTimeTripwire.cpp
    src/common/RealTimeTripwireReporter.cpp
    src/common/AppLogger.cpp
)

# Kept as a function so the long include and link lists live in exactly one place.
function(tocco_add_core_library target_name)
    add_library(${target_name} STATIC ${TOCCO_CORE_SOURCES})
    target_include_directories(${target_name} PUBLIC
        src
        thirdparty
        thirdparty/signalsmith-stretch
        thirdparty/verovio/include
        thirdparty/verovio/include/vrv
        thirdparty/verovio/include/crc
        thirdparty/verovio/include/midi
        thirdparty/verovio/include/hum
        thirdparty/verovio/include/json
        thirdparty/verovio/include/pugi
        thirdparty/verovio/include/tuning-library
        thirdparty/verovio/include/zip
        thirdparty/verovio/libmei/dist
        thirdparty/verovio/libmei/addons
        "${juce_SOURCE_DIR}/modules"
    )
    target_link_libraries(${target_name} PUBLIC
        juce::juce_core
        juce::juce_cryptography
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_gui_basics
        juce::juce_gui_extra
        juce::juce_graphics
        juce::juce_events
        verovio
    )
    target_compile_definitions(${target_name} PUBLIC JUCE_PLUGINHOST_VST3=1)
    if (MSVC)
        target_compile_options(${target_name} PUBLIC /FS)
    endif()
endfunction()

tocco_add_core_library(musique_core)

# F77: native codecs run in a deadline-owned child, never inside the DAW process.
add_executable(ToccoMovieWorker src/app/MovieWorkerMain.cpp src/state/MovieService.cpp)
target_include_directories(ToccoMovieWorker PRIVATE src)
target_link_libraries(ToccoMovieWorker PRIVATE juce::juce_core juce::juce_graphics
    juce::juce_audio_formats juce::juce_cryptography juce::juce_events)
target_compile_definitions(ToccoMovieWorker PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
# Hearing H2: the words reader runs whisper.cpp in its own program, never inside the song window.
add_executable(ToccoWordsWorker src/app/WordsWorkerMain.cpp)
target_include_directories(ToccoWordsWorker PRIVATE src)
target_link_libraries(ToccoWordsWorker PRIVATE whisper juce::juce_core juce::juce_audio_basics
    juce::juce_audio_formats)
target_compile_definitions(ToccoWordsWorker PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
# The voice detector (Silero v6.2.0, MIT, 885 KB) ships beside the app: it is small, and with it
# Whisper reads only where a voice is heard. It is the copy inside the pinned whisper.cpp source;
# its SHA-256 (2aa269b7...6987) equals Hugging Face's ggml-org/whisper-vad ggml-silero-v6.2.0.bin.
add_custom_command(TARGET ToccoWordsWorker POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${whisper_SOURCE_DIR}/models/for-tests-silero-v6.2.0-ggml.bin"
    "$<TARGET_FILE_DIR:ToccoWordsWorker>/ggml-silero-v6.2.0.bin")
# R32: tocco-mcp.exe, the connector an AI app starts to reach Tocco. Native (no Python),
# installed beside Tocco.exe, answers the handshake and tool list even before a window is open.
add_executable(ToccoMcp src/bridge/ToccoMcpMain.cpp src/bridge/ConnectorChannel.cpp src/common/AppPaths.cpp src/common/InstanceLock.cpp src/agent/AiConnections.cpp)
set_target_properties(ToccoMcp PROPERTIES OUTPUT_NAME tocco-mcp)
target_include_directories(ToccoMcp PRIVATE src)
target_link_libraries(ToccoMcp PRIVATE juce::juce_core)
target_compile_definitions(ToccoMcp PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)


# Deliberately faulty worker for deadline/malformed-reply proofs; never installed.
add_executable(MovieFaultWorker tools/MovieFaultWorker.cpp)
set_target_properties(MovieFaultWorker PROPERTIES OUTPUT_NAME ToccoMovieFaultWorker)
target_include_directories(MovieFaultWorker PRIVATE src)
target_link_libraries(MovieFaultWorker PRIVATE juce::juce_core)
target_compile_definitions(MovieFaultWorker PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)


# Explicit qualification tool; never packaged or registered as a plugin.
add_executable(f71_plugin_probe EXCLUDE_FROM_ALL tools/f71_plugin_probe.cpp src/engine/MockPluginSupport_disabled.cpp)
add_library(f71_clap_fault MODULE EXCLUDE_FROM_ALL tests/fixtures/f71_clap_fault.cpp)
target_include_directories(f71_clap_fault PRIVATE thirdparty/clap/include)
set_target_properties(f71_clap_fault PROPERTIES PREFIX "" SUFFIX ".clap")
target_link_libraries(f71_plugin_probe PRIVATE musique_core)
add_custom_command(TARGET f71_plugin_probe POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:verovio> $<TARGET_FILE_DIR:f71_plugin_probe>)

# The two implementations of the mock-plugin seam. Exactly one is linked into any
# given executable; the library above deliberately contains neither, which is what
# lets it be compiled a single time and shared by both.
set(TOCCO_MOCKS_DISABLED src/engine/MockPluginSupport_disabled.cpp)
set(TOCCO_MOCKS_TESTING  src/engine/MockPluginSupport_testing.cpp)

# 4. Tocco: Main application executable.
#
# Two binaries from one main.cpp: Tocco.exe is what a user runs and contains no
# test scaffolding; Tocco_testing.exe is what tests/e2e/*.py drive, because those
# suites assert on the mock plugins and cannot run against a clean build.
function(tocco_add_app target_name mock_impl)
    if (WIN32)
        add_executable(${target_name} WIN32
            src/app/main.cpp
            ${mock_impl}
            assets/app_icon.rc
            src/app/tocco_long_paths.manifest # F72: paths past 260 characters
        )
    else()
        add_executable(${target_name}
            src/app/main.cpp
            ${mock_impl}
        )
    endif()
    target_link_libraries(${target_name} PRIVATE musique_core)
endfunction()

tocco_add_app(Tocco "${TOCCO_MOCKS_DISABLED}")
tocco_add_app(Tocco_testing "${TOCCO_MOCKS_TESTING}")
target_compile_definitions(Tocco_testing PRIVATE TOCCO_TESTING)
add_dependencies(Tocco ToccoMovieWorker ToccoWordsWorker)
add_dependencies(Tocco_testing ToccoMovieWorker)

# Verovio loads its fonts from a data/ folder beside the executable and links
# against its own DLL. Every runnable target lands in the SAME output directory,
# so this copy must happen exactly once: when three targets each ran it as their
# own POST_BUILD step, parallel builds raced writing the same files and the build
# failed. Doing it after Tocco links, and making the other runnables depend on
# Tocco, serialises it without needing a lock.
add_custom_command(TARGET Tocco POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/verovio/data"
        "$<TARGET_FILE_DIR:Tocco>/data"
    # F52: this is an owned runtime publication, not a merge. copy_directory
    # leaves renamed/deleted loops behind and made the built app expose files
    # that no longer existed in the source manifest.
    COMMAND ${CMAKE_COMMAND} -E remove_directory
        "$<TARGET_FILE_DIR:Tocco>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:Tocco>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/guest"
        "$<TARGET_FILE_DIR:Tocco>/guest"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:verovio>"
        "$<TARGET_FILE_DIR:Tocco>"
    COMMENT "Copying Verovio resources, assets, guest script, and DLL to the runtime directory..."
)
add_dependencies(Tocco_testing Tocco)

# R32: after Tocco links, ask it for its tool list and save it beside the app as
# tools-catalogue.json (what tocco-mcp.exe answers with while Tocco is closed). The same
# step REFUSES a list a strict AI client would reject, so that fails here, not on a user's PC.
add_custom_command(TARGET Tocco POST_BUILD
    COMMAND ${Python3_EXECUTABLE} -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/write_tool_catalogue.py"
            "$<TARGET_FILE:Tocco>" "$<TARGET_FILE_DIR:Tocco>/tools-catalogue.json"
    COMMENT "Saving and checking Tocco's MCP tool list (tools-catalogue.json)"
    VERBATIM)
add_dependencies(ToccoMcp Tocco)

# 5. unit_tests: Standalone test runner target
add_executable(unit_tests
    src/app/tocco_long_paths.manifest # F72: the tests save into the same long folders the app does
    tests/unit/test_runner.cpp
    tests/unit/TestFixtures.cpp
    tests/unit/test_plugin_folders_and_exclusions.cpp
    tests/unit/test_r29_a_cut_must_cut.cpp
    tests/unit/test_f53_room_for_the_song.cpp
    tests/unit/test_f53_streaming.cpp
    tests/unit/test_f53_stretches_on_disk.cpp
    tests/unit/test_f53_admission.cpp
    tests/unit/test_f53_wait_for_room.cpp
    tests/unit/test_f53_song_switch_parity.cpp
    tests/unit/test_f53_resource_health.cpp
    tests/unit/test_f54_stage1_operations.cpp
    tests/unit/test_f54_stage2_tunings.cpp
    tests/unit/test_f54_stage3_explore.cpp
    tests/unit/test_f55_stage1_contract.cpp
    tests/unit/test_f55_stage2_packs.cpp
    tests/unit/test_f55_stage3_surfaces.cpp
    tests/unit/test_f56_continuity.cpp
    tests/unit/test_f75_clear_question.cpp
    tests/unit/test_practice_feedback.cpp
    tests/unit/test_f78_lessons.cpp
    tests/unit/test_f78_panel.cpp
    tests/unit/test_f79_away_from_the_desk.cpp
    tests/unit/test_f80_parity_release.cpp
    tests/unit/test_post_runway_repairs.cpp
    tests/unit/test_r32_mcp_conformance.cpp
    tests/unit/test_r32_ai_connections.cpp
    tests/unit/test_r35_any_ai_at_the_door.cpp
    tests/unit/test_r36_second_retest.cpp
    tests/unit/test_r37_third_retest.cpp
    tests/unit/test_r39_keep_as_recorded.cpp
    tests/unit/test_r39_song_feel.cpp
    tests/unit/test_r39_stems_folder.cpp
    tests/unit/test_hearing_h1.cpp
    tests/unit/test_hearing_h4.cpp
    tests/unit/test_hearing_h2.cpp
    tests/unit/test_hearing_h3.cpp
    tests/unit/test_hearing_h5a.cpp
    tests/unit/test_hearing_h5b.cpp
    tests/unit/test_hearing_h5c.cpp
    tests/unit/test_hearing_h5d.cpp
    tests/unit/test_r32_selection.cpp
    tests/unit/test_r32_harmony.cpp
    tests/unit/test_r32_window_follows_ai.cpp
    tests/unit/test_r33_stress_findings.cpp
    tests/unit/test_r38_token_costs.cpp
    tests/unit/test_f77_movie_clock.cpp
    tests/unit/test_f77_movie_state.cpp
    tests/unit/test_f77_movie_service.cpp
    tests/unit/test_f76_melody_turns.cpp
    tests/unit/test_instrument_levels.cpp
    tests/unit/test_playback_is_the_file.cpp
    tests/unit/test_r28_sitting1_test_isolation.cpp
    tests/unit/test_r28_sitting2_transactional_save.cpp
    tests/unit/test_r28_sitting3_job_ownership.cpp
    tests/unit/test_r28_sitting4_immutable_separation.cpp
      tests/unit/test_r28_sitting5_freeze_render_fidelity.cpp
      tests/unit/test_r28_sitting6_arrangement_invariants.cpp
    tests/unit/test_r27_sitting1_the_frame.cpp
    tests/unit/test_r27_sitting2_the_browser_returns.cpp
    tests/unit/test_r27_sitting2b_the_menu_bar_outlives_its_model.cpp
    tests/unit/test_r27_sitting3_door_fixtures.cpp
    tests/unit/test_f32c_sitting1_the_clock_follows_the_map.cpp
    tests/unit/test_f32c_sitting2_playback_obeys_the_stretch.cpp
    tests/unit/test_f32c_sitting3_signatures_and_transpose.cpp
    tests/unit/test_f32c_sitting4_the_corpus_regresses.cpp
    tests/unit/test_f32c_sitting4_the_lane_agrees_with_the_ruler.cpp
    tests/unit/JobQueueTest.cpp
    tests/unit/test_r25s1_the_detector_sees_the_rule.cpp
    tests/unit/test_r25s2_a_project_that_resembles_a_song.cpp
    tests/unit/test_r25s3_the_remainder_and_the_bound.cpp
    tests/unit/test_r25s3_rt_callgraph_gate.cpp
    tests/unit/test_r26s1_the_ledger.cpp
    tests/unit/test_r26s2_the_sweep.cpp
    tests/unit/test_r26s3_tests_that_touch_the_program.cpp
    tests/unit/test_f31c_sitting1_detector.cpp
    tests/unit/test_f31c_sitting2_placeholders.cpp
    tests/unit/test_f31c_sitting3_names.cpp
    tests/unit/test_version.cpp
    tests/unit/test_guest_client.cpp
    tests/unit/test_sine_render.cpp
    tests/unit/test_commands.cpp
    tests/unit/test_shadow.cpp
    tests/unit/test_gui_events.cpp
    tests/unit/test_finish.cpp
    tests/unit/test_layout_geometry.cpp
    tests/unit/test_mixer_console.cpp
    tests/unit/test_score_view.cpp
    tests/unit/test_r31_score_export.cpp
    tests/unit/test_f57_s1_input_setup.cpp
    tests/unit/test_f57_s1_setup_and_tuner.cpp
    tests/unit/test_f57_s1_midi_routing.cpp
    tests/unit/test_f57_s2_capture_timing.cpp
    tests/unit/test_f57_s3_failure_and_recovery.cpp
    tests/unit/test_f58_take_windows.cpp
    tests/unit/test_f59_s1_edit_lock.cpp
    tests/unit/test_f59_s1_edit_grid.cpp
    tests/unit/test_f59_s1_region_edits.cpp
    tests/unit/test_f60_note_editing.cpp
    tests/unit/test_f61_timing_and_reverse.cpp
    tests/unit/test_f61_rendering.cpp
    tests/unit/test_f62_pitch.cpp
    tests/unit/test_f63_timeline.cpp
    tests/unit/test_f59_s2_sections.cpp
    tests/unit/test_f59_s1_selection.cpp
    tests/unit/test_f59_s3_autoscroll.cpp
    tests/unit/test_f59_s3_recovery.cpp
    tests/unit/test_f59_s2_agent_sections.cpp
    tests/unit/test_budget_dialog_crash.cpp
    tests/unit/test_theory_tray.cpp
    tests/unit/test_lyric_mapper.cpp
    tests/unit/test_syllable_splitter.cpp
    tests/unit/test_distribute_lyrics_dialog.cpp
    tests/unit/test_staleness_evaluator.cpp
    tests/unit/test_signalsmith_stretch.cpp
    tests/unit/test_stretch_f3b.cpp
    tests/unit/test_level_meters.cpp
    tests/unit/test_insert_chain.cpp
    tests/unit/test_routing_and_busses.cpp
    tests/unit/test_f5_sitting2.cpp
    tests/unit/test_f6_plugin_window.cpp
    tests/unit/test_f7_cycle_and_repeat.cpp
    tests/unit/test_f8_empty_project.cpp
    tests/unit/test_r12_s3_crash_grade.cpp
    tests/unit/test_takes_and_comping.cpp
    tests/unit/test_f15_cents_door.cpp
    tests/PickYourVoiceTest.cpp
    tests/TruePitchTest.cpp
    tests/unit/test_f16_the_first_hour.cpp
    tests/unit/test_f17_job_switches.cpp
    tests/unit/test_f10_f18_voice_and_pitch_switches.cpp
    tests/unit/AutomationWriteTest.cpp
    tests/unit/test_p2_sitting1_record_voice.cpp
    tests/unit/test_p2_sitting2_same_samples.cpp
    tests/unit/test_p2_sitting3_no_silent_failures.cpp
    tests/unit/test_f21_move_track.cpp
    tests/unit/test_f20c_sitting1_loops.cpp
    tests/unit/test_f20c_sitting2_mp3.cpp
    tests/unit/test_f20c_sitting3_demo.cpp
    tests/unit/test_f22_sounds_box.cpp
    tests/unit/test_f23_sitting1_effects.cpp
    tests/unit/test_f23_sitting2_presets.cpp
    tests/unit/test_f23_sitting3_instruments.cpp
    tests/unit/test_f24_sitting1_loops.cpp
    tests/unit/test_f24_sitting2_transposition.cpp
    tests/unit/test_f24_sitting3_export.cpp
    tests/unit/test_p4_sitting1_single_write.cpp
    tests/unit/test_p4_sitting2_saving_safety.cpp
    tests/unit/test_p4_sitting3_security.cpp
    tests/unit/test_f25_crossfades_comping.cpp
    tests/unit/test_f26_sitting1_render_buffer.cpp
    tests/unit/test_f26_sitting2_measurements.cpp
    tests/unit/test_f26_sitting3_verifier.cpp
    tests/unit/test_f27_seat_inside_machine.cpp
    tests/unit/test_f28_seat_actually_sits.cpp
    tests/unit/test_r18_sitting1_templates.cpp
    tests/unit/test_r18_sitting2_song_opens_tomorrow.cpp
    tests/unit/test_r18_sitting3_safe_deletions.cpp
    tests/unit/test_r18_sitting4_audio_thread_safety.cpp
    tests/unit/test_r18_sitting5_the_last_inch.cpp
    tests/unit/test_f29_sitting1_ears_that_hear_in_tune.cpp
    tests/unit/test_f29_sitting2_ears_that_hear_in_tune.cpp
    tests/unit/test_f29_sitting3_ears_that_hear_in_tune.cpp
    tests/unit/test_f31_sitting1_loops.cpp
    tests/unit/test_f31_sitting2_loops.cpp
    tests/unit/test_f31_sitting3_loops.cpp
    tests/unit/test_r19_sitting1_release_rt_verify.cpp
    tests/unit/test_r19_sitting2_tests_that_can_fail.cpp
    tests/unit/test_r19_sitting3_residue.cpp
    tests/unit/test_f32_sitting1_tempo_map.cpp
    tests/unit/test_f32_sitting2_engine_follows_map.cpp
    tests/unit/test_f32_sitting3_tempo_lane_gui.cpp
    tests/unit/test_f32_sitting4_rt_and_corpus.cpp
    tests/unit/test_f33_sitting1_master_inserts.cpp
    tests/unit/test_f33_sitting2_master_monitoring.cpp
    tests/unit/test_f33_sitting3_ducking_sidechains.cpp
    tests/unit/test_f33c_sitting1_the_master_is_a_destination.cpp
    tests/unit/test_f33c_sitting2_ducking_that_ducks.cpp
    tests/unit/test_f33c_sitting3_the_strip_does_something.cpp
    tests/unit/test_f34_sitting1_punch_audio.cpp
    tests/unit/test_f34c_sitting1_punch_replaces_the_span.cpp
    tests/unit/test_f34_sitting2_cycle_countin.cpp
    tests/unit/test_f34c_sitting2_the_roll_and_the_refusals.cpp
    tests/unit/test_f34_sitting3_gate17_mcp.cpp
    tests/unit/test_f35_sitting1_offline_render_service.cpp
    tests/unit/test_f35_sitting2_freeze_cpu.cpp
    tests/unit/test_f35_sitting3_stems_aac.cpp
    tests/unit/test_f36_sitting1_pdc.cpp
    tests/unit/test_f36_sitting2_clap.cpp
    tests/unit/test_f71_plugins.cpp
    tests/unit/test_f72_take_away.cpp
    tests/unit/test_f73_capacity.cpp
    tests/unit/test_f73_edit_cost.cpp
    tests/unit/test_f74_help.cpp
    tests/unit/test_f36_sitting3_crash.cpp
    tests/unit/test_f37_sitting1_notation_edits.cpp
    tests/unit/test_f37_sitting2_pitch_editor.cpp
    tests/unit/test_f37_sitting3_automation_trim.cpp
    tests/unit/test_f38_sitting1_region_voice.cpp
    tests/unit/test_f38_sitting2_double_take.cpp
    tests/unit/test_f38_sitting3_shadow_voice.cpp
    tests/unit/test_f38_sitting4_stack_part.cpp
    tests/unit/test_f39_sitting1_drummer_characters.cpp
    tests/unit/test_f39_sitting2_amp_pedals.cpp
    tests/unit/test_f39_sitting3_effect_suite.cpp
    tests/unit/test_f39c_sitting1_every_effect_everywhere.cpp
    tests/unit/test_f39c_sitting2_automation_and_presets.cpp
    tests/unit/test_f39c_sitting3_drummers_and_rt.cpp
    tests/unit/test_f40_sitting1_job_persistence.cpp
    tests/unit/test_f40_sitting2_undo_session.cpp
    tests/unit/test_f41_sitting1_finish_and_publish.cpp
    tests/unit/test_f41_sitting2_ostinati_handoff.cpp
    tests/unit/test_f43_sitting1_import_analysis.cpp
    tests/unit/test_f43_sitting2_stem_separation.cpp
    tests/unit/test_f43_sitting3_arrangement_proposals.cpp
    tests/unit/test_f43_sitting4_arrangement_variations.cpp
    tests/unit/test_f43c_the_variation_you_can_keep.cpp
    tests/unit/test_f44_sitting1_the_hands_report_back.cpp
    tests/unit/test_f44_sitting2_assert_by_ear.cpp
    tests/unit/test_f44_sitting3_generated_catalogue.cpp
    tests/unit/test_f44_sitting4_report_and_wiring.cpp
    tests/unit/test_f47_sitting1_sample_paths_with_spaces.cpp
    tests/unit/test_f64_stage1_the_player_reads_the_whole_file.cpp
    tests/unit/test_f64_stage2_a_patch_brings_its_own_effects.cpp
    tests/unit/test_f64_stage1_the_corpus_check.cpp
    tests/unit/test_f64_stage2_a_patch_brings_its_level.cpp
    tests/unit/test_f64_stage2_find_an_instrument.cpp
    tests/unit/test_f64_stage2_my_own_patch.cpp
    tests/unit/test_f64_stage3_no_silent_substitute.cpp
    tests/unit/test_f64_stage3_listening_clips.cpp
    tests/unit/test_f65_stage1_direction.cpp
    tests/unit/test_f65_stage2_follow.cpp
    tests/unit/test_f65_stage3_whole_song.cpp
    tests/unit/test_f65_listening_clips.cpp
    tests/unit/test_f67_stage1_patch_controls.cpp
    tests/unit/test_f67_stage2_arpeggiator.cpp
    tests/unit/test_f67_stage3_performance.cpp
    tests/unit/test_f67_gui_sound_controls.cpp
    tests/unit/test_f67_listening_clips.cpp
    tests/unit/test_f68_stage1_mixer.cpp
    tests/unit/test_f68_stage2_automation.cpp
    tests/unit/test_f68_stage3_final_sound.cpp
    tests/unit/test_f68_clips.cpp
    tests/unit/test_f69_effects.cpp
    tests/unit/test_f70_rigs.cpp
    tests/unit/test_generated_audio_cleanup.cpp
    tests/unit/test_quit_keeps_undo.cpp
    tests/unit/test_f47_sitting2_the_sound_you_heard.cpp
    tests/unit/test_f47_sitting3_three_starter_songs.cpp
    tests/unit/test_f47_the_instrument_picker_names_a_file_it_cannot_open.cpp
    tests/unit/test_f48_sitting1_a_timing_edit_moves_the_note.cpp
    tests/unit/test_f48_sitting2_the_timing_editor.cpp
    tests/unit/test_f48_sitting3_quantize_and_parts.cpp
    tests/unit/test_f48_sitting4_the_edit_survives_and_sounds_clean.cpp
    tests/unit/test_f49_sitting1_named_versions.cpp
    tests/unit/test_f49_sitting2_compare_listen_archive.cpp
    tests/unit/test_f49_sitting3_approved_export.cpp
    tests/unit/test_f50_stage1_focused_context.cpp
    tests/unit/test_f50_stage2_scoped_proposal.cpp
    tests/unit/test_f50_stage3_original_candidate_audio.cpp
    tests/unit/test_f51_control_report_dispositions.cpp
    tests/unit/test_f51_stage2_check_my_controls.cpp
    tests/unit/test_f51_stage1_sizes_and_finishes.cpp
    tests/unit/test_f51_loops_first_use.cpp
    tests/unit/test_f52_stage2_library_lifecycle.cpp
    tests/unit/test_f52_stage2_instrument_reference_sequences.cpp
    tests/unit/test_f52_stage2_shelf_choices.cpp
    tests/unit/test_f52_instrument_audition.cpp
    tests/unit/test_f52_loop_audition.cpp
    tests/unit/test_f66_library.cpp
    tests/unit/test_f52_library_packs.cpp
    tests/unit/test_r30_stage1_no_surprises.cpp
    tests/unit/test_r30_stage2_one_preview.cpp
    tests/unit/test_r30_stage3_lifetimes_and_paths.cpp
    tests/unit/test_r30_stage4_background_and_diagnostics.cpp
    tests/unit/test_f45_sitting1_a_set_of_regions.cpp
    tests/unit/test_f45_sitting2_sections_across_the_top.cpp
    tests/unit/test_f45_sitting3_curve_you_hear.cpp
    tests/unit/test_f46_the_separator_that_learned.cpp
    tests/unit/test_r20_sitting1_render_parity.cpp
    tests/unit/test_r20_sitting2_every_effect_prepared.cpp
    tests/unit/test_r20_sitting3_sitting4_doors.cpp
    tests/unit/test_r21_sitting1_paths_by_policy.cpp
    tests/unit/test_r21_sitting2_untrusted_project_file.cpp
    tests/unit/test_r21_sitting3_smaller_doors.cpp
    tests/unit/test_r22_sitting1_a_project_owns_its_audio.cpp
    tests/unit/test_r22_sitting2_a_warning_not_a_funeral.cpp
    tests/unit/test_r22_sitting3_the_serialiser_enumerates.cpp
    tests/unit/test_r22_sitting4_found_by_driving_it.cpp
    tests/unit/test_r23_sitting1_loudness_is_measured.cpp
    tests/unit/test_r23_sitting2_confidence_is_computed.cpp
    tests/unit/test_r23_sitting3_the_check_that_checks.cpp
    tests/unit/test_r24_gate_forgeries.cpp
    tests/unit/test_r24_sitting3_rule27a.cpp
    tests/unit/test_r24s5_the_reply_finds_its_way_home.cpp
    tests/unit/UIBoundsGuardTest.cpp
    ${TOCCO_MOCKS_TESTING}
)
target_link_libraries(unit_tests PRIVATE Catch2::Catch2 musique_core)
add_dependencies(unit_tests ToccoMovieWorker MovieFaultWorker ToccoWordsWorker)
if(WIN32)
    target_link_libraries(unit_tests PRIVATE mfplat mfreadwrite mfuuid propsys)
endif()

# PRIVATE, and only on test executables. No shared-core header reads this, so it
# cannot change a class definition between translation units. The unit runner
# uses it for test-only cases; Tocco_testing uses it only in main.cpp to install
# an isolated writable-data root before application startup.
target_compile_definitions(unit_tests PRIVATE TOCCO_TESTING)

# R27 sitting 1. HEADROOM, NOT THE FIX.
#
# The default main-thread stack is 1,048,576 bytes. On 2026-09-02 one test
# function asked for 1,136,096 of them -- two AudioEngines in two SECTIONs of one
# TEST_CASE -- and 153 more functions asked for 500-600 KB apiece, leaving
# whatever they call less than half a stack. Heaping the big objects
# (tests/unit/TestFixtures.h, enforced by tools/check_stack_objects.py) is the
# fix. This is the margin that keeps the near-miss population off the edge while
# the engine keeps growing.
#
# Deliberately NOT on Tocco: the program's stack is the one Sowily runs on, and a
# frame that needs eight megabytes there is a defect this rule exists to catch.
if(MSVC)
    target_link_options(unit_tests PRIVATE /STACK:8388608)
    target_link_options(Tocco_testing PRIVATE /STACK:8388608)
endif()

# R27 sitting 2b. Release built no symbols of any kind, so a Release crash dump
# could name ntdll and ucrtbase and nothing of ours. The fault that stopped
# sitting 2 read as "unit_tests.exe!func_0c4950", which is not a name anybody
# can act on, and three attempts to guess the cause failed.
#
# /MAP asks the linker to write a plain-text list of every symbol and its
# address next to the binary. It is read by tools/read_hang_dump.py, which turns
# an address in a dump into the actual function name.
#
# Deliberately /MAP and not /DEBUG: /MAP changes nothing about the code the
# compiler emits, while /DEBUG silently turns OFF /OPT:REF and /OPT:ICF and so
# links a DIFFERENT program from the one Sowily runs. A diagnostic that changes
# the thing being diagnosed is the fault this milestone keeps finding, not a
# tool for it.
if(MSVC)
    target_link_options(unit_tests PRIVATE $<$<CONFIG:Release>:/MAP>)
    target_link_options(Tocco PRIVATE $<$<CONFIG:Release>:/MAP>)
endif()

# Register tests
# WORKING_DIRECTORY, because several tests resolve relative paths -- "tools/",
# "assets/", "tests/fixtures/" -- and ctest otherwise runs the executable from the
# build directory, where none of those exist. Run by hand from the repo root the
# same tests pass; run under ctest they failed regardless of what the code did,
# which makes ctest's verdict say nothing about the code.
add_test(NAME unit_tests COMMAND unit_tests WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# unit_tests shares the output directory with Tocco, so it inherits the assets
# copied above rather than racing to copy its own.
add_dependencies(unit_tests Tocco)

# F44: a reachability promise without a generated harness case (or a published
# geometry key for a direct control) is a build failure, not a smaller report.
add_custom_target(control_harness_catalogue_check ALL
    COMMAND ${Python3_EXECUTABLE} tools/check_control_harness_catalogue.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    VERBATIM)
add_dependencies(Tocco control_harness_catalogue_check)

# ------------------------------------------------------------------------------
# 6. CPack and Installation Targets (Milestone F12)
# ------------------------------------------------------------------------------
include(GNUInstallDirs)

# Install executable
install(TARGETS Tocco ToccoMovieWorker ToccoWordsWorker ToccoMcp
    RUNTIME DESTINATION .
)
install(FILES "$<TARGET_FILE_DIR:ToccoWordsWorker>/ggml-silero-v6.2.0.bin" DESTINATION .)
# R32: the saved tool list tocco-mcp.exe answers with while the window is closed.
install(FILES "$<TARGET_FILE_DIR:Tocco>/tools-catalogue.json" DESTINATION .)

# Install required shared libraries (e.g. verovio.dll)
install(FILES $<TARGET_FILE:verovio>
    DESTINATION .
)

# Install runtime asset directories
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    DESTINATION .
    PATTERN "*.rc" EXCLUDE
    PATTERN "mock_*.json" EXCLUDE
    PATTERN "*.versions" EXCLUDE
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/verovio/data"
    DESTINATION .
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/guest"
    DESTINATION .
    PATTERN "__pycache__" EXCLUDE
    PATTERN "*.pyc" EXCLUDE
    PATTERN "stubborn_child_fixture.py" EXCLUDE
)

# Install root documentation and notices
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/MANUAL.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt"
    DESTINATION .
)

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/developer/loop-pack-format.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/FIRST-SONG.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/NSIS-LICENSE.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/collaboration-history.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/MOVIES.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/CAPABILITIES.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/RELEASE-NOTES-0.1.0.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/RELEASING.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/developer/REMOTE.md" DESTINATION developer)

# Put the compiler's redistributable DLLs beside the app: a clean PC must not
# depend on some other program having installed the Visual C++ runtime first.
if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ".")
    include(InstallRequiredSystemLibraries)
    foreach(required_runtime msvcp140.dll vcruntime140.dll vcruntime140_1.dll)
        set(runtime_found FALSE)
        foreach(runtime_file IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
            get_filename_component(runtime_name "${runtime_file}" NAME)
            string(TOLOWER "${runtime_name}" runtime_name)
            if(runtime_name STREQUAL required_runtime AND EXISTS "${runtime_file}")
                set(runtime_found TRUE)
            endif()
        endforeach()
        if(NOT runtime_found)
            message(FATAL_ERROR "Required redistributable missing: ${required_runtime}. Repair the Visual C++ build tools before packaging.")
        endif()
    endforeach()
endif()

# The manifest describes actual installed bytes, including runtime DLLs.
configure_file(tools/WritePackageManifest.cmake.in WritePackageManifest.cmake @ONLY)
install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/WritePackageManifest.cmake")

# Configure CPack
set(CPACK_VERBATIM_VARIABLES ON)
set(CPACK_PACKAGE_NAME "Tocco")
set(CPACK_PACKAGE_VENDOR "Sowily")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "AI-Native Digital Audio Workstation")
set(CPACK_PACKAGE_VERSION_MAJOR 0)
set(CPACK_PACKAGE_VERSION_MINOR 1)
set(CPACK_PACKAGE_VERSION_PATCH 1)
set(CPACK_PACKAGE_VERSION "0.1.7")
# R32: the downloaded file is Tocco-Setup.exe; the portable ZIP is named apart from it
# (cmake/CPackOptions.cmake decides per package).
set(CPACK_PROJECT_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CPackOptions.cmake")

# Portable builds are explicit; release packaging requires a Windows installer.
option(TOCCO_BUILD_INSTALLER "Build the Windows installer as well as the portable ZIP" OFF)
set(CPACK_GENERATOR "ZIP")
if (TOCCO_BUILD_INSTALLER)
    find_program(NSIS_PATH makensis HINTS "$ENV{ProgramFiles}/NSIS" REQUIRED)
    list(APPEND CPACK_GENERATOR "NSIS")
endif()

# R32 (Sowily, 2026-11-04: "so easy a 6 year old could install it ... there are choices in
# there that don't make sense"): Tocco's own installer script, cmake/nsis/NSIS.template.in.
# Welcome -> Install -> Finish ("Open Tocco" ticked); per-user, so no administrator box; an
# older Tocco is replaced without asking; songs and settings are never touched.
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/nsis")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Tocco")
set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY "Tocco")
set(CPACK_NSIS_DISPLAY_NAME "Tocco")
set(CPACK_NSIS_PACKAGE_NAME "Tocco")
set(CPACK_NSIS_HELP_LINK "https://github.com/swylie2010/Tocco/issues")
set(CPACK_NSIS_URL_INFO_ABOUT "https://github.com/swylie2010/Tocco")
set(CPACK_NSIS_COMPRESSOR "zlib")
# The honest caution, as one ordinary sentence -- not a banner, not in the name.
set(CPACK_NSIS_DEFINES [=[
!define MUI_WELCOMEPAGE_TITLE "Install Tocco"
!define MUI_WELCOMEPAGE_TEXT "Tocco is a place to make music, on your own or with an AI.$\r$\n$\r$\nPress Install. When it finishes, Tocco opens, and you will find it in the Start menu.$\r$\n$\r$\nTocco is young; if anything breaks, please tell us at github.com/swylie2010/Tocco/issues."
]=])
set(CPACK_NSIS_CONTACT "Sowily")

include(CPack)
