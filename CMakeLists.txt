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

# 3. musique_core: Main static library for state and engine components
add_library(musique_core STATIC
    src/engine/AudioEngine.cpp
    src/state/UndoStack.cpp
    src/state/PathUtils.cpp
    src/agent/McpServer.cpp
    src/ui/MainComponent.cpp
    src/ui/AppMenuBarModel.cpp
    src/ui/PianoRollEditor.cpp
    src/ui/LoopBrowserPanel.cpp
    src/ui/MixerPanel.cpp
    src/ui/ChannelStrip.cpp
    src/ui/ConsoleView.cpp
    src/ui/TrackHeaderComponent.cpp
    src/ui/MetalLookAndFeel.cpp
    src/ui/LcdDisplay.cpp
    src/ui/MetalStatusBar.cpp
    src/ui/KeyboardComponent.cpp
    src/ui/ScoreView.cpp
    src/common/RealTimeTripwire.cpp
)
target_include_directories(musique_core PUBLIC
    src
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
target_link_libraries(musique_core PUBLIC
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
target_compile_definitions(musique_core PUBLIC 
    JUCE_PLUGINHOST_VST3=1
    TOCCO_TESTING
)

# 4. Tocco: Main application executable
if (WIN32)
    add_executable(Tocco WIN32
        src/app/main.cpp
        assets/app_icon.rc
    )
else()
    add_executable(Tocco
        src/app/main.cpp
    )
endif()
target_link_libraries(Tocco PRIVATE musique_core)
if (MSVC)
    target_link_options(Tocco PRIVATE "/ENTRY:mainCRTStartup")
endif()

# 5. unit_tests: Standalone test runner target
add_executable(unit_tests
    tests/unit/test_trivial.cpp
    tests/unit/test_version.cpp
    tests/unit/test_sine_render.cpp
    tests/unit/test_commands.cpp
    tests/unit/test_shadow.cpp
    tests/unit/test_gui_events.cpp
    tests/unit/test_finish.cpp
    tests/unit/test_layout_geometry.cpp
    tests/unit/test_mixer_console.cpp
    tests/unit/test_score_view.cpp
    tests/unit/test_theory_tray.cpp
)
target_link_libraries(unit_tests PRIVATE Catch2::Catch2 musique_core)

# Register tests
add_test(NAME unit_tests COMMAND unit_tests)

# Copy Verovio resources (fonts, etc.) and DLL to output directories post-build
add_custom_command(TARGET Tocco POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/verovio/data"
        "$<TARGET_FILE_DIR:Tocco>/data"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:verovio>"
        "$<TARGET_FILE_DIR:Tocco>"
    COMMENT "Copying Verovio resources and DLL to Tocco runtime directory..."
)

add_custom_command(TARGET unit_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/verovio/data"
        "$<TARGET_FILE_DIR:unit_tests>/data"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:verovio>"
        "$<TARGET_FILE_DIR:unit_tests>"
    COMMENT "Copying Verovio resources and DLL to unit_tests runtime directory..."
)
