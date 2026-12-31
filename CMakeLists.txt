cmake_minimum_required(VERSION 3.20)
project(PlexShell VERSION 0.1.0 LANGUAGES C RC)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "PlexShell currently targets Windows only.")
endif()

# Dependencies: libvterm, libssh2. Point CMAKE_PREFIX_PATH at an MSYS2 UCRT64
# prefix (e.g. C:/msys64/ucrt64) or install them with vcpkg.
find_path(VTERM_INCLUDE_DIR NAMES vterm.h REQUIRED)
find_library(VTERM_LIBRARY NAMES vterm vterm-0 REQUIRED)
find_path(SSH2_INCLUDE_DIR NAMES libssh2.h REQUIRED)
find_library(SSH2_LIBRARY NAMES ssh2 libssh2 REQUIRED)

add_library(deps INTERFACE)
target_include_directories(deps INTERFACE ${VTERM_INCLUDE_DIR} ${SSH2_INCLUDE_DIR})
target_link_libraries(deps INTERFACE ${VTERM_LIBRARY} ${SSH2_LIBRARY})

set(PLEX_COMMON_DEFS UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
set(PLEX_WARNINGS -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

# ---------------- core library (shared by app and tests) ----------------
add_library(plexcore STATIC
    src/core/util.c
    src/core/ini.c
    src/core/xsh.c
    src/core/config.c
    src/core/keymap.c
    src/core/theme.c
    src/core/encoding.c
    src/core/known_hosts.c
    src/core/logger.c
    src/core/zmodem.c
    src/core/x11.c
    src/core/login_script.c
    src/core/shell_integration.c
    src/core/prompt_detect.c
    src/core/prompt_match.c
    src/core/xftp.c
    src/core/ping.c
    src/core/sftp_util.c
    src/term/term.c
)
target_include_directories(plexcore PUBLIC src)
target_compile_definitions(plexcore PUBLIC ${PLEX_COMMON_DEFS})
target_compile_options(plexcore PRIVATE ${PLEX_WARNINGS})
target_link_libraries(plexcore PUBLIC deps crypt32 bcrypt shell32 ole32 uuid user32 advapi32 iphlpapi)

# ---------------- application ----------------
set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} -c 65001")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/main.c")
    add_executable(PlexShell WIN32
        src/main.c
        src/ssh/session.c
        src/ssh/sftp.c
        src/ui/app.c
        src/ui/pane.c
        src/ui/chrome.c
        src/ui/render.c
        src/ui/dialogs.c
        src/ui/notify.c
        src/ui/filebrowser.c
        src/ui/resources.rc
    )
    target_include_directories(PlexShell PRIVATE src src/ui)
    target_compile_definitions(PlexShell PRIVATE ${PLEX_COMMON_DEFS} PLEX_VERSION="${PROJECT_VERSION}")
    target_compile_options(PlexShell PRIVATE ${PLEX_WARNINGS})
    target_link_options(PlexShell PRIVATE -municode)
    target_link_libraries(PlexShell PRIVATE
        plexcore
        ws2_32 d2d1 dwrite d3d11 dxgi dcomp comctl32 comdlg32 imm32 dwmapi shlwapi gdi32 msimg32 user32 shell32 ole32 uuid)
    set_target_properties(PlexShell PROPERTIES RC_FLAGS "-I${CMAKE_CURRENT_SOURCE_DIR}/src/ui -c 65001")
endif()

# ---------------- tests ----------------
add_executable(plex_tests tests/test_main.c)
target_include_directories(plex_tests PRIVATE src tests)
target_compile_definitions(plex_tests PRIVATE ${PLEX_COMMON_DEFS})
target_compile_options(plex_tests PRIVATE ${PLEX_WARNINGS})
target_link_libraries(plex_tests PRIVATE plexcore ws2_32)
add_test(NAME plex_tests COMMAND plex_tests)

# Optional: copy runtime DLLs next to the executables (MSYS2 UCRT64 layout).
set(PLEX_MINGW_BIN "" CACHE PATH "Directory containing MinGW runtime DLLs to copy next to built exes")
if(PLEX_MINGW_BIN)
    set(PLEX_RUNTIME_DLLS
        libvterm-0.dll libssh2-1.dll libcrypto-4-x64.dll libcrypto-3-x64.dll
        libgcc_s_seh-1.dll libwinpthread-1.dll libiconv-2.dll libintl-8.dll
        libunistring-6.dll libidn2-0.dll libnettle-9.dll libhogweed-7.dll libgnutls-30.dll
        libgmp-10.dll libp11-kit-0.dll libtasn1-6.dll libzstd.dll libbrotlidec.dll libunistring-5.dll
        libz-1.dll libwinpthread-1.dll zlib1.dll
    )
    foreach(_dll ${PLEX_RUNTIME_DLLS})
        if(EXISTS "${PLEX_MINGW_BIN}/${_dll}")
            add_custom_command(TARGET plex_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PLEX_MINGW_BIN}/${_dll}" "$<TARGET_FILE_DIR:plex_tests>")
            if(TARGET PlexShell)
                add_custom_command(TARGET PlexShell POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PLEX_MINGW_BIN}/${_dll}" "$<TARGET_FILE_DIR:PlexShell>")
            endif()
        endif()
    endforeach()
endif()
