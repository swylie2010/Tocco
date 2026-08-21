cmake_minimum_required(VERSION 3.20)
project(Tocco LANGUAGES C CXX)

# Require C++20 for lock-free alignment and modern language primitives
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(JUCE_PLUGINHOST_VST3=1)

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

# 2. Fetch Catch2 v3.4.0 (Modern C++ Test Framework)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG f90e8f50a6e76e3492ee9aadfe1014677c4807d2
)
FetchContent_MakeAvailable(Catch2)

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
add_subdirectory(thirdparty/verovio/cmake)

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
    src/engine/AudioEngine.cpp
    src/engine/JobQueue.cpp
    src/engine/PitchAnalyzer.cpp
    src/state/UndoStack.cpp
    src/state/StalenessEvaluator.cpp
    src/state/PathUtils.cpp
    src/agent/McpServer.cpp
    src/agent/GuestServiceClient.cpp
    src/ui/MainComponent.cpp
    src/ui/AppMenuBarModel.cpp
    src/ui/PianoRollEditor.cpp
    src/ui/LoopBrowserPanel.cpp
    src/ui/MixerPanel.cpp
    src/ui/ChannelStrip.cpp
    src/ui/ConsoleView.cpp
    src/ui/TrackHeaderComponent.cpp
    src/ui/InsertSlotListComponent.cpp
    src/ui/MetalLookAndFeel.cpp
    src/ui/LcdDisplay.cpp
    src/ui/MetalStatusBar.cpp
    src/ui/KeyboardComponent.cpp
    src/ui/ScoreView.cpp
    src/ui/DistributeLyricsDialog.cpp
    src/common/RealTimeTripwire.cpp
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
    )
    target_link_libraries(${target_name} PUBLIC
        juce::juce_core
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

# 5. unit_tests: Standalone test runner target
add_executable(unit_tests
    tests/unit/JobQueueTest.cpp
    tests/unit/test_trivial.cpp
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
    tests/unit/AutomationWriteTest.cpp
    tests/unit/test_serializer_completeness.cpp
    ${TOCCO_MOCKS_TESTING}
)
target_link_libraries(unit_tests PRIVATE Catch2::Catch2 musique_core)

# PRIVATE, and only on the test executable. No header in src/ reads this any
# more, so it cannot change the definition of a class between translation units
# -- it now means nothing except "this is the test binary", which is what the
# remaining #ifdefs in tests/unit/*.cpp are asking.
target_compile_definitions(unit_tests PRIVATE TOCCO_TESTING)

# Register tests
add_test(NAME unit_tests COMMAND unit_tests)

# unit_tests shares the output directory with Tocco, so it inherits the assets
# copied above rather than racing to copy its own.
add_dependencies(unit_tests Tocco)

# ------------------------------------------------------------------------------
# 6. CPack and Installation Targets (Milestone F12)
# ------------------------------------------------------------------------------
include(GNUInstallDirs)

# Install executable
install(TARGETS Tocco
    RUNTIME DESTINATION .
)

# Install required shared libraries (e.g. verovio.dll)
install(FILES $<TARGET_FILE:verovio>
    DESTINATION .
)

# Install runtime asset directories
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    DESTINATION .
    PATTERN "*.rc" EXCLUDE
    PATTERN "mock_*.json" EXCLUDE
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/verovio/data"
    DESTINATION .
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/guest"
    DESTINATION .
)

# Install root documentation and notices
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt"
    DESTINATION .
)

# Configure CPack
set(CPACK_PACKAGE_NAME "Tocco")
set(CPACK_PACKAGE_VENDOR "Sowily")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "AI-Native Digital Audio Workstation")
set(CPACK_PACKAGE_VERSION_MAJOR 0)
set(CPACK_PACKAGE_VERSION_MINOR 1)
set(CPACK_PACKAGE_VERSION_PATCH 0)
set(CPACK_PACKAGE_VERSION "0.1.0-mvp")
set(CPACK_PACKAGE_FILE_NAME "Tocco-0.1.0-mvp-win64")

# Generates ZIP (and NSIS installer if NSIS is installed on the host machine)
set(CPACK_GENERATOR "ZIP")
find_program(NSIS_PATH makensis)
if (NSIS_PATH)
    list(APPEND CPACK_GENERATOR "NSIS")
endif()

# NSIS specific settings (Install per-user to %LOCALAPPDATA%\Tocco to avoid admin prompt)
set(CPACK_NSIS_INSTALL_ROOT "$LOCALAPPDATA")
set(CPACK_NSIS_DISPLAY_NAME "Tocco DAW")
set(CPACK_NSIS_PACKAGE_NAME "Tocco DAW")
set(CPACK_NSIS_CONTACT "Sowily")
set(CPACK_NSIS_CREATE_ICONS_EXTRA
    "CreateShortCut '$SMPROGRAMS\\\\$STARTMENU_FOLDER\\\\Tocco.lnk' '$INSTDIR\\\\Tocco.exe'"
)
set(CPACK_NSIS_DELETE_ICONS_EXTRA
    "Delete '$SMPROGRAMS\\\\$STARTMENU_FOLDER\\\\Tocco.lnk'"
)
set(CPACK_NSIS_MODIFY_PATH OFF)

include(CPack)

