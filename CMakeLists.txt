cmake_minimum_required(VERSION 3.25)

project(xcMusic
    VERSION 0.7.2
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

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

# System dependencies via pkg-config
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client wayland-egl)
pkg_check_modules(OPENGL REQUIRED IMPORTED_TARGET opengl egl)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(TAGLIB REQUIRED IMPORTED_TARGET taglib)
pkg_check_modules(CODECS REQUIRED IMPORTED_TARGET vorbis vorbisfile opus opusfile flac)
pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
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
    "${IMGUI_DIR}/imgui_demo.cpp"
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
# Main Executable: xcMusic
# -----------------------------------------------------------------------------
add_executable(xcMusic
    src/main.cpp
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
    src/ui/ui_state.cpp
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

target_include_directories(xcMusic PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_include_directories(xcMusic SYSTEM PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniaudio"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb"
)

target_compile_options(xcMusic PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
)

target_link_libraries(xcMusic PRIVATE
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
