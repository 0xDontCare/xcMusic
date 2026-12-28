cmake_minimum_required(VERSION 3.25)

project(xcMusic
    VERSION 1.3.0
    DESCRIPTION "High-density cross-platform (Linux/Wayland & Windows 7+) music player with Classical DSP AutoDJ Engine"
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

# Shared cross-platform dependencies via pkg-config
# Note: FLAC decoding is provided directly by miniaudio's built-in dr_flac; libFLAC is not needed.
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(TAGLIB REQUIRED IMPORTED_TARGET taglib)
pkg_check_modules(CODECS REQUIRED IMPORTED_TARGET vorbis vorbisfile opus opusfile ogg)
pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
pkg_check_modules(FFTW3F REQUIRED IMPORTED_TARGET fftw3f)

if(WIN32)
    enable_language(RC)

    set(RUBBERBAND_SINGLE_CPP "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rubberband/single/RubberBandSingle.cpp")
    if(NOT EXISTS "${RUBBERBAND_SINGLE_CPP}")
        message(FATAL_ERROR "RubberBand source not found in third_party/rubberband. Run ./scripts/setup_deps.sh first.")
    endif()
    set(XXHASH_HDR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xxhash/xxhash.h")
    if(NOT EXISTS "${XXHASH_HDR}")
        message(FATAL_ERROR "xxhash.h not found in third_party/xxhash. Run ./scripts/setup_deps.sh first.")
    endif()

    add_library(rubberband_win STATIC "${RUBBERBAND_SINGLE_CPP}")
    target_include_directories(rubberband_win SYSTEM PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rubberband"
    )
    target_compile_options(rubberband_win PRIVATE -O3 -w)
else()
    pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
    pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client wayland-egl)
    pkg_check_modules(OPENGL REQUIRED IMPORTED_TARGET opengl egl)
    pkg_check_modules(FONTCONFIG IMPORTED_TARGET fontconfig)
    pkg_check_modules(RUBBERBAND REQUIRED IMPORTED_TARGET rubberband)
    pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
    pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
endif()

# -----------------------------------------------------------------------------
# Third-Party Static Target: Mbed TLS 3.6 LTS (TLS 1.3 + X.509 + PSA Crypto)
# -----------------------------------------------------------------------------
set(MBEDTLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls")
if(NOT EXISTS "${MBEDTLS_DIR}/include/mbedtls/ssl.h")
    message(FATAL_ERROR "Mbed TLS not found in third_party/mbedtls. Run ./scripts/setup_deps.sh first.")
endif()

file(GLOB _MBEDTLS_SRCS CONFIGURE_DEPENDS "${MBEDTLS_DIR}/library/*.c")
add_library(mbedtls_xcm STATIC
    ${_MBEDTLS_SRCS}
    "${CMAKE_CURRENT_SOURCE_DIR}/src/net/mbedtls_win7_entropy.c"
)

target_include_directories(mbedtls_xcm SYSTEM PUBLIC
    "${MBEDTLS_DIR}/include"
)
target_include_directories(mbedtls_xcm PRIVATE
    "${MBEDTLS_DIR}/library"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(mbedtls_xcm PUBLIC
    "MBEDTLS_USER_CONFIG_FILE=\"net/mbedtls_xcm_config.h\""
)
target_compile_options(mbedtls_xcm PRIVATE -O1 -fno-strict-aliasing -w)

if(WIN32)
    target_compile_definitions(mbedtls_xcm PUBLIC
        _WIN32_WINNT=0x0601
        WINVER=0x0601
    )
    target_link_libraries(mbedtls_xcm PUBLIC
        Threads::Threads
        ws2_32
        advapi32
    )
else()
    target_link_libraries(mbedtls_xcm PUBLIC
        Threads::Threads
    )
endif()

# -----------------------------------------------------------------------------
# Third-Party Static Target: Dear ImGui
#   - Linux:   SDL3 + OpenGL 3.3 / 2.1 + FreeType
#   - Windows: Native Win32 HWND + Direct3D 9 (D3D11 WARP fallback) + FreeType
# -----------------------------------------------------------------------------
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
if(NOT EXISTS "${IMGUI_DIR}/imgui.h")
    message(FATAL_ERROR "Dear ImGui not found in third_party/imgui. Run ./scripts/setup_deps.sh first.")
endif()

set(_IMGUI_SRCS
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/misc/freetype/imgui_freetype.cpp"
)
if(WIN32)
    list(APPEND _IMGUI_SRCS
        "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_dx9.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/imgui_dx11_win7.cpp"
    )
else()
    list(APPEND _IMGUI_SRCS
        "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp"
    )
endif()

add_library(imgui STATIC ${_IMGUI_SRCS})

target_include_directories(imgui SYSTEM PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    "${IMGUI_DIR}/misc/freetype"
)

target_compile_definitions(imgui PUBLIC
    IMGUI_ENABLE_FREETYPE
    IMGUI_USE_WCHAR32
)

if(WIN32)
    target_compile_definitions(imgui PUBLIC
        _WIN32_WINNT=0x0601
        WINVER=0x0601
        NOMINMAX
    )
    target_link_libraries(imgui PUBLIC
        PkgConfig::FREETYPE
        d3d9
        gdi32
        imm32
        dwmapi
    )
else()
    target_link_libraries(imgui PUBLIC
        PkgConfig::SDL3
        PkgConfig::OPENGL
        PkgConfig::FREETYPE
    )
endif()

# -----------------------------------------------------------------------------
# Core Static Library: xcmusic_core (shared by xcMusic and xcMusic_tests)
# -----------------------------------------------------------------------------
set(_XCMUSIC_PLATFORM_SRCS
    src/platform/platform_fs.cpp
    src/platform/single_instance.cpp
)
if(WIN32)
    list(APPEND _XCMUSIC_PLATFORM_SRCS
        src/platform/win32_dwm_glass.cpp
        src/platform/win32_desktop_service.cpp
        src/ui/app_window_win32.cpp
    )
else()
    list(APPEND _XCMUSIC_PLATFORM_SRCS
        src/mpris/mpris_service.c
        src/ui/wayland_blur.cpp
        src/ui/app_window_sdl_gl.cpp
    )
endif()

add_library(xcmusic_core STATIC
    ${_XCMUSIC_PLATFORM_SRCS}
    src/core/app_paths.cpp
    src/dsp/dsp_primitives.c
    src/dsp/fft_analyzer.cpp
    src/audio/remote_track_cache.cpp
    src/audio/decoder.cpp
    src/audio/audio_engine.cpp
    src/audio/replaygain_scanner.cpp
    src/autodj/indexer.cpp
    src/autodj/planner.cpp
    src/autodj/mixer.cpp
    src/db/database.cpp
    src/db/library_scanner.cpp
    src/net/mini_json.cpp
    src/net/net_socket.cpp
    src/net/net_identity.cpp
    src/net/http_tls.cpp
    src/net/lan_firewall.cpp
    src/net/lan_service.cpp
    src/net/qr_code.cpp
    src/net/radio_broadcaster.cpp
    src/net/radio_http_server.cpp
    src/net/radio_service.cpp
    src/ui/ui_async_worker.cpp
    src/ui/ui_state_core.cpp
    src/ui/ui_state_search.cpp
    src/ui/ui_state_queue.cpp
    src/ui/ui_state_metadata.cpp
    src/ui/ui_state_autodj.cpp
    src/ui/ui_state_session.cpp
    src/ui/ui_state_radio.cpp
    src/ui/headless_tui.cpp
    src/ui/theme_loader.cpp
    src/ui/theme.cpp
    src/ui/aero_glass.cpp
    src/ui/widgets/popup_helpers.cpp
    src/ui/widgets/table_helpers.cpp
    src/ui/panels/title_bar.cpp
    src/ui/panels/top_deck.cpp
    src/ui/panels/media_library_panel.cpp
    src/ui/panels/live_radio_panel.cpp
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
    mbedtls_xcm
    Threads::Threads
    PkgConfig::SQLITE3
    PkgConfig::TAGLIB
    PkgConfig::CODECS
    PkgConfig::FREETYPE
    PkgConfig::FFTW3F
)

if(WIN32)
    target_compile_definitions(xcmusic_core PUBLIC
        _WIN32_WINNT=0x0601
        WINVER=0x0601
        NOMINMAX
        XXH_INLINE_ALL
    )
    target_include_directories(xcmusic_core SYSTEM PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xxhash"
    )
    target_link_libraries(xcmusic_core PUBLIC
        rubberband_win
        d3d9
        comdlg32
        gdi32
        user32
        shell32
        ole32
        oleaut32
        uuid
        dwmapi
        winmm
        comctl32
        shlwapi
        imm32
        version
        setupapi
        ws2_32
        iphlpapi
    )
else()
    target_link_libraries(xcmusic_core PUBLIC
        PkgConfig::SDL3
        PkgConfig::WAYLAND
        PkgConfig::OPENGL
        PkgConfig::RUBBERBAND
        PkgConfig::XXHASH
        PkgConfig::SYSTEMD
        m
        dl
    )
    if(FONTCONFIG_FOUND)
        target_compile_definitions(xcmusic_core PUBLIC XCMUSIC_HAS_FONTCONFIG=1)
        target_link_libraries(xcmusic_core PUBLIC PkgConfig::FONTCONFIG)
    endif()
endif()

# -----------------------------------------------------------------------------
# Production Application Executable: xcMusic
# -----------------------------------------------------------------------------
set(_XCMUSIC_APP_SRCS src/main.cpp)
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/win7/xcmusic.rc")
    list(APPEND _XCMUSIC_APP_SRCS packaging/win7/xcmusic.rc)
endif()

add_executable(xcMusic ${_XCMUSIC_APP_SRCS})

target_compile_options(xcMusic PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
)

target_link_libraries(xcMusic PRIVATE
    xcmusic_core
)

if(WIN32)
    set_target_properties(xcMusic PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MINGW)
        target_link_options(xcMusic PRIVATE "-mwindows")
    endif()

    # Thin Windows 7 SP1+ console-subsystem launcher so cmd.exe / PowerShell stay attached
    add_executable(xcMusic-cli tools/xcmusic_cli_win.cpp)
    target_compile_options(xcMusic-cli PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_definitions(xcMusic-cli PRIVATE _WIN32_WINNT=0x0601 WINVER=0x0601)
    target_link_libraries(xcMusic-cli PRIVATE shell32)
    if(MINGW)
        target_link_options(xcMusic-cli PRIVATE "-mconsole")
    endif()
else()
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
endif()

# -----------------------------------------------------------------------------
# Portable Install Rules (used by scripts/package_linux.sh & package_win7.sh)
# -----------------------------------------------------------------------------
install(TARGETS xcMusic
    RUNTIME DESTINATION .
)
if(WIN32)
    install(TARGETS xcMusic-cli
        RUNTIME DESTINATION .
    )
endif()
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/themes"
    DESTINATION .
    FILES_MATCHING PATTERN "*.theme"
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        DESTINATION .
    )
endif()
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_LICENSES.md"
    DESTINATION .
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/docs/manual.html")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/manual.html"
        DESTINATION .
    )
endif()
if(NOT WIN32)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcMusic.desktop")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcMusic.desktop"
            DESTINATION .
        )
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcmusic.xml")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcmusic.xml"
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
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/configure_firewall.sh")
        install(PROGRAMS
            "${CMAKE_CURRENT_SOURCE_DIR}/packaging/configure_firewall.sh"
            DESTINATION .
        )
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcmusic-radio.service")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/xcmusic-radio.service"
            DESTINATION .
        )
    endif()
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
        tests/test_lan_mesh.cpp
        tests/test_live_radio.cpp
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

    pkg_check_modules(VORBISENC IMPORTED_TARGET vorbisenc)
    if(VORBISENC_FOUND)
        target_compile_definitions(xcMusic_tests PRIVATE XCMUSIC_HAS_VORBISENC=1)
        target_link_libraries(xcMusic_tests PRIVATE PkgConfig::VORBISENC)
    endif()

    if(MINGW)
        # Override -mwindows inherited from sdl3.pc so test output flows to console/pipes
        target_link_options(xcMusic_tests PRIVATE "-mconsole")
    endif()

    set(_XCMUSIC_SUITES db_library audio_dsp autodj replaygain ui_themes mpris lan_mesh live_radio)
    foreach(_suite IN LISTS _XCMUSIC_SUITES)
        add_test(
            NAME ${_suite}
            COMMAND xcMusic_tests --suite ${_suite}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        )
    endforeach()
endif()
