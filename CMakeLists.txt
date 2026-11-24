cmake_minimum_required(VERSION 3.25)

project(xcMusic
    VERSION 1.0.0
    DESCRIPTION "High-density Linux/Wayland music player with Classical DSP AutoDJ Engine"
    LANGUAGES C CXX
)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json for clangd and tooling
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build standalone test suite by default in Debug builds; exclude from Release builds by default
set(_XCMUSIC_TESTS_DEFAULT OFF)
if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_XCMUSIC_TESTS_DEFAULT ON)
endif()
option(XCMUSIC_BUILD_TESTS "Build standalone xcMusic_tests verification executable and register CTest suites" ${_XCMUSIC_TESTS_DEFAULT})

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

# System dependencies via pkg-config
# Note: FLAC decoding is provided directly by miniaudio's built-in dr_flac; libFLAC is not needed.
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client wayland-egl)
pkg_check_modules(OPENGL REQUIRED IMPORTED_TARGET opengl egl)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(TAGLIB REQUIRED IMPORTED_TARGET taglib)
pkg_check_modules(CODECS REQUIRED IMPORTED_TARGET vorbis vorbisfile opus opusfile)
pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
pkg_check_modules(FONTCONFIG IMPORTED_TARGET fontconfig)
pkg_check_modules(RUBBERBAND REQUIRED IMPORTED_TARGET rubberband)
pkg_check_modules(FFTW3F REQUIRED IMPORTED_TARGET fftw3f)
pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)

# -----------------------------------------------------------------------------
# Third-Party Static Target: Dear ImGui (with SDL3, OpenGL3, FreeType)
# -----------------------------------------------------------------------------
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
if(NOT EXISTS "${IMGUI_DIR}/imgui.h")
    message(FATAL_ERROR "Dear ImGui not found in third_party/imgui. Run ./scripts/setup_deps.sh first.")
endif()

add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp"
    "${IMGUI_DIR}/misc/freetype/imgui_freetype.cpp"
)

target_include_directories(imgui SYSTEM PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    "${IMGUI_DIR}/misc/freetype"
)

target_compile_definitions(imgui PUBLIC
    IMGUI_ENABLE_FREETYPE
    IMGUI_USE_WCHAR32
)

target_link_libraries(imgui PUBLIC
    PkgConfig::SDL3
    PkgConfig::OPENGL
    PkgConfig::FREETYPE
)

# -----------------------------------------------------------------------------
# Core Static Library: xcmusic_core (shared by xcMusic and xcMusic_tests)
# -----------------------------------------------------------------------------
add_library(xcmusic_core STATIC
    src/core/app_paths.cpp
    src/dsp/dsp_primitives.c
    src/dsp/fft_analyzer.cpp
    src/audio/decoder.cpp
    src/audio/audio_engine.cpp
    src/audio/replaygain_scanner.cpp
    src/autodj/indexer.cpp
    src/autodj/planner.cpp
    src/autodj/mixer.cpp
    src/db/database.cpp
    src/db/library_scanner.cpp
    src/mpris/mpris_service.c
    src/ui/ui_async_worker.cpp
    src/ui/ui_state_core.cpp
    src/ui/ui_state_search.cpp
    src/ui/ui_state_queue.cpp
    src/ui/ui_state_metadata.cpp
    src/ui/ui_state_autodj.cpp
    src/ui/ui_state_session.cpp
    src/ui/theme_loader.cpp
    src/ui/theme.cpp
    src/ui/wayland_blur.cpp
    src/ui/aero_glass.cpp
    src/ui/widgets/popup_helpers.cpp
    src/ui/widgets/table_helpers.cpp
    src/ui/panels/title_bar.cpp
    src/ui/panels/top_deck.cpp
    src/ui/panels/media_library_panel.cpp
    src/ui/panels/autodj_panel.cpp
    src/ui/panels/visualizations_panel.cpp
    src/ui/panels/browser_panel.cpp
    src/ui/panels/playlist_queue_panel.cpp
    src/ui/panels/modals.cpp
    src/ui/app_window.cpp
)

target_include_directories(xcmusic_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_include_directories(xcmusic_core SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniaudio"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb"
)

target_compile_options(xcmusic_core PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
)

target_link_libraries(xcmusic_core PUBLIC
    imgui
    Threads::Threads
    PkgConfig::SDL3
    PkgConfig::WAYLAND
    PkgConfig::OPENGL
    PkgConfig::SQLITE3
    PkgConfig::TAGLIB
    PkgConfig::CODECS
    PkgConfig::FREETYPE
    PkgConfig::RUBBERBAND
    PkgConfig::FFTW3F
    PkgConfig::XXHASH
    PkgConfig::SYSTEMD
    m
    dl
)

if(FONTCONFIG_FOUND)
    target_compile_definitions(xcmusic_core PUBLIC XCMUSIC_HAS_FONTCONFIG=1)
    target_link_libraries(xcmusic_core PUBLIC PkgConfig::FONTCONFIG)
endif()

# -----------------------------------------------------------------------------
# Production Application Executable: xcMusic
# -----------------------------------------------------------------------------
add_executable(xcMusic
    src/main.cpp
)

target_compile_options(xcMusic PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
)

target_link_libraries(xcMusic PRIVATE
    xcmusic_core
)

# Portable $ORIGIN/lib RPATH on Linux ELF (DT_RPATH via --disable-new-dtags so
# bundled runtime libraries and their transitive dependencies resolve from ./lib)
set_target_properties(xcMusic PROPERTIES
    BUILD_RPATH "$ORIGIN/lib"
    INSTALL_RPATH "$ORIGIN/lib"
    INSTALL_RPATH_USE_LINK_PATH FALSE
)
if(UNIX AND NOT APPLE)
    target_link_options(xcMusic PRIVATE "-Wl,--disable-new-dtags")
endif()

# -----------------------------------------------------------------------------
# Portable Linux Install Rules (used by scripts/package_linux.sh)
# -----------------------------------------------------------------------------
install(TARGETS xcMusic
    RUNTIME DESTINATION .
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/themes"
    DESTINATION .
    FILES_MATCHING PATTERN "*.theme"
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        DESTINATION .
    )
endif()
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.md"
    DESTINATION .
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcMusic.desktop")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcMusic.desktop"
        DESTINATION .
    )
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/run_xcmusic.sh" AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/install_desktop.sh")
    install(PROGRAMS
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/run_xcmusic.sh"
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/install_desktop.sh"
        DESTINATION .
    )
endif()

# -----------------------------------------------------------------------------
# Optional Standalone Test Runner & CTest Registration: xcMusic_tests
# -----------------------------------------------------------------------------
if(XCMUSIC_BUILD_TESTS)
    enable_testing()

    add_executable(xcMusic_tests
        tests/test_main.cpp
        tests/test_helpers.cpp
        tests/test_db_library.cpp
        tests/test_audio_dsp.cpp
        tests/test_autodj.cpp
        tests/test_replaygain.cpp
        tests/test_ui_themes.cpp
        tests/test_mpris.cpp
    )

    target_include_directories(xcMusic_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )

    target_compile_options(xcMusic_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wno-unused-parameter
    )

    target_link_libraries(xcMusic_tests PRIVATE
        xcmusic_core
    )

    set(_XCMUSIC_SUITES db_library audio_dsp autodj replaygain ui_themes mpris)
    foreach(_suite IN LISTS _XCMUSIC_SUITES)
        add_test(
            NAME ${_suite}
            COMMAND xcMusic_tests --suite ${_suite}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        )
    endforeach()
endif()
