cmake_minimum_required(VERSION 3.21)

project(DFiptvPlayer
        VERSION 1.3.0
        DESCRIPTION "IPTV playlist player (M3U/M3U8) with multi-window VLC playback"
        LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "DFiptvPlayer targets Windows (WinHTTP / Win32 embedding).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin)

option(DFIPTV_STATIC_RUNTIME "Link the MSVC runtime statically" ON)
if(DFIPTV_STATIC_RUNTIME AND MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# --- GLFW -------------------------------------------------------------------
set(GLFW_BUILD_DOCS      OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES  OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL         OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE)

# --- nlohmann/json ----------------------------------------------------------
set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE)

# --- Dear ImGui -------------------------------------------------------------
# Pinned to a release tag rather than the moving `docking` branch: ImGui 1.92
# replaced the font atlas API (PushFont signature, ImFontAtlas::Build), so an
# unpinned checkout silently breaks the UI code.
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.9b-docking
    GIT_SHALLOW    TRUE)

# --- libVLC (video playback, embedded in-process) ---------------------------
# The official win64 build ships the SDK (headers + import libs) alongside the
# runtime DLLs and codec plugins, so one download covers build and runtime.
# libVLC is LGPL: we link against it dynamically and ship it unmodified.
set(DFIPTV_VLC_VERSION "3.0.21" CACHE STRING "libVLC version to bundle")
# Note: the .7z package is the one that carries sdk/include and sdk/lib; the
# .zip of the same version ships only the portable player.
FetchContent_Declare(vlc
    URL      https://download.videolan.org/pub/videolan/vlc/${DFIPTV_VLC_VERSION}/win64/vlc-${DFIPTV_VLC_VERSION}-win64.7z
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

FetchContent_MakeAvailable(glfw nlohmann_json imgui)
FetchContent_MakeAvailable(vlc)

# Extraction may or may not strip the archive's top-level directory, so locate
# the SDK rather than assuming a fixed layout.
find_path(VLC_INCLUDE_DIR
    NAMES vlc/vlc.h
    PATHS ${vlc_SOURCE_DIR}/sdk/include
          ${vlc_SOURCE_DIR}/vlc-${DFIPTV_VLC_VERSION}/sdk/include
    NO_DEFAULT_PATH REQUIRED)
find_library(VLC_LIBRARY
    NAMES libvlc vlc
    PATHS ${vlc_SOURCE_DIR}/sdk/lib
          ${vlc_SOURCE_DIR}/vlc-${DFIPTV_VLC_VERSION}/sdk/lib
    NO_DEFAULT_PATH REQUIRED)
get_filename_component(VLC_SDK_LIB_DIR "${VLC_LIBRARY}" DIRECTORY)
get_filename_component(VLC_RUNTIME_DIR "${VLC_SDK_LIB_DIR}/../.." ABSOLUTE)

if(NOT EXISTS "${VLC_RUNTIME_DIR}/libvlc.dll")
    message(FATAL_ERROR "libvlc.dll not found under ${VLC_RUNTIME_DIR}")
endif()
message(STATUS "libVLC runtime: ${VLC_RUNTIME_DIR}")

add_library(libvlc SHARED IMPORTED)
set_target_properties(libvlc PROPERTIES
    IMPORTED_LOCATION             "${VLC_RUNTIME_DIR}/libvlc.dll"
    IMPORTED_IMPLIB               "${VLC_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${VLC_INCLUDE_DIR}")

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC glfw)
target_compile_definitions(imgui PUBLIC
    IMGUI_DEFINE_MATH_OPERATORS
    IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

# ---------------------------------------------------------------------------
# Application
# ---------------------------------------------------------------------------
set(DFIPTV_SOURCES
    src/main.cpp
    src/app/App.cpp
    src/app/WindowChrome.cpp
    src/core/Log.cpp
    src/core/Util.cpp
    src/core/Http.cpp
    src/parser/M3uParser.cpp
    src/storage/Storage.cpp
    src/player/VlcPlayer.cpp
    src/player/VideoSurface.cpp
    src/player/PlaybackQueue.cpp
    src/player/MultiPlayer.cpp
    src/player/ThumbnailService.cpp
    src/ui/Theme.cpp
    src/ui/Fonts.cpp
    src/ui/TextureCache.cpp
    src/ui/MainView.cpp
    src/ui/PlaylistPanel.cpp
    src/ui/ChannelBrowser.cpp
    src/ui/FavoritesView.cpp
    src/ui/CellOverlay.cpp)

add_executable(DFiptvPlayer WIN32 ${DFIPTV_SOURCES} res/app.rc)

target_include_directories(DFiptvPlayer PRIVATE src)
# Release com símbolos (PDB) para que um crash do usuário tenha pilha legível.
target_compile_options(DFiptvPlayer PRIVATE $<$<CONFIG:Release>:/Zi>)
target_link_options(DFiptvPlayer PRIVATE $<$<CONFIG:Release>:/DEBUG>)
target_link_libraries(DFiptvPlayer PRIVATE
    imgui
    glfw
    nlohmann_json::nlohmann_json
    libvlc
    opengl32
    winhttp
    ws2_32
    shell32
    comdlg32     # open/save dialogs for settings export
    ole32
    oleaut32     # WIC (thumbnail decoding)
    windowscodecs
    shlwapi
    dwmapi
    comctl32
    crypt32)

target_compile_definitions(DFiptvPlayer PRIVATE
    UNICODE _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    DFIPTV_VERSION="${PROJECT_VERSION}")

if(MSVC)
    target_compile_options(DFiptvPlayer PRIVATE /W4 /permissive- /utf-8 /MP /wd4100)
    # /MANIFEST:NO because res/app.rc already embeds our own manifest; letting
    # the linker generate a second one is a duplicate-resource error.
    target_link_options(DFiptvPlayer PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)
endif()

# ---------------------------------------------------------------------------
# Player smoke test (not built by default: cmake --build build --target DFiptvPlayerSmoke)
# Opens a live HLS stream and a radio stream through MultiPlayer.
# ---------------------------------------------------------------------------
add_executable(DFiptvPlayerSmoke EXCLUDE_FROM_ALL
    tests/player/PlayerSmoke.cpp
    src/core/Log.cpp
    src/core/Util.cpp
    src/player/MultiPlayer.cpp
    src/player/ThumbnailService.cpp
    src/player/VlcPlayer.cpp
    src/player/VideoSurface.cpp)
target_include_directories(DFiptvPlayerSmoke PRIVATE src)
target_link_libraries(DFiptvPlayerSmoke PRIVATE libvlc user32 gdi32 shell32 shlwapi ole32 oleaut32 windowscodecs advapi32)
target_compile_definitions(DFiptvPlayerSmoke PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_custom_command(TARGET DFiptvPlayerSmoke POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_RUNTIME_DIR}/libvlc.dll"     $<TARGET_FILE_DIR:DFiptvPlayerSmoke>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_RUNTIME_DIR}/libvlccore.dll" $<TARGET_FILE_DIR:DFiptvPlayerSmoke>)

# ---------------------------------------------------------------------------
# Staging / install
# ---------------------------------------------------------------------------
add_custom_command(TARGET DFiptvPlayer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:DFiptvPlayer>/assets)

# --- VLC plugin whitelist -----------------------------------------------------
# vlc/plugins.txt is the only list of libVLC plugins the app uses. The same list
# is baked into the installer (generated header) and copied for development
# builds, so both ship exactly the same plugins.
set(DFIPTV_VLC_PLUGIN_LIST ${CMAKE_SOURCE_DIR}/vlc/plugins.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DFIPTV_VLC_PLUGIN_LIST})
file(STRINGS ${DFIPTV_VLC_PLUGIN_LIST} DFIPTV_VLC_RAW)
set(DFIPTV_VLC_PLUGINS "")
foreach(line IN LISTS DFIPTV_VLC_RAW)
    string(REGEX REPLACE "#.*$" "" line "${line}")
    string(STRIP "${line}" line)
    if(line MATCHES "\\.dll$")
        string(REPLACE "\\" "/" line "${line}")
        list(APPEND DFIPTV_VLC_PLUGINS "${line}")
    endif()
endforeach()
list(LENGTH DFIPTV_VLC_PLUGINS DFIPTV_VLC_PLUGIN_COUNT)
message(STATUS "libVLC plugin whitelist: ${DFIPTV_VLC_PLUGIN_COUNT} plugins")

set(DFIPTV_GEN_DIR ${CMAKE_BINARY_DIR}/generated)
set(_hdr "// Generated by CMake from vlc/plugins.txt. Do not edit.\n#pragma once\nnamespace dfiptv::setup {\ninline constexpr const char* kVlcPlugins[] = {\n")
foreach(p ${DFIPTV_VLC_PLUGINS})
    string(APPEND _hdr "    \"${p}\",\n")
endforeach()
string(APPEND _hdr "};\n} // namespace dfiptv::setup\n")
file(WRITE ${DFIPTV_GEN_DIR}/VlcPlugins.h "${_hdr}")

# libVLC needs its two DLLs next to the exe and its whitelisted plugins in ./plugins.
set(_vlc_copy_cmds "")
set(_vlc_dirs "")
foreach(p ${DFIPTV_VLC_PLUGINS})
    get_filename_component(_d "${p}" DIRECTORY)
    list(APPEND _vlc_dirs "${_d}")
    list(APPEND _vlc_copy_cmds
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${VLC_RUNTIME_DIR}/plugins/${p}" "$<TARGET_FILE_DIR:DFiptvPlayer>/plugins/${p}")
endforeach()
list(REMOVE_DUPLICATES _vlc_dirs)
set(_vlc_mkdirs "")
foreach(d ${_vlc_dirs})
    list(APPEND _vlc_mkdirs COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:DFiptvPlayer>/plugins/${d}")
endforeach()

add_custom_command(TARGET DFiptvPlayer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_RUNTIME_DIR}/libvlc.dll"     $<TARGET_FILE_DIR:DFiptvPlayer>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_RUNTIME_DIR}/libvlccore.dll" $<TARGET_FILE_DIR:DFiptvPlayer>
    COMMAND ${CMAKE_COMMAND} -E rm -rf $<TARGET_FILE_DIR:DFiptvPlayer>/plugins
    ${_vlc_mkdirs}
    ${_vlc_copy_cmds}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_RUNTIME_DIR}/vlc-cache-gen.exe" $<TARGET_FILE_DIR:DFiptvPlayer>
    # Without plugins/plugins.dat libVLC loads every plugin DLL to index them on
    # each start (4-8 s against ~0.5 s with the cache). Built from the staged copy.
    COMMAND "${VLC_RUNTIME_DIR}/vlc-cache-gen.exe" $<TARGET_FILE_DIR:DFiptvPlayer>/plugins
    COMMENT "Staging libVLC runtime (${DFIPTV_VLC_PLUGIN_COUNT} plugins)")

install(TARGETS DFiptvPlayer RUNTIME DESTINATION .)
install(FILES "${VLC_RUNTIME_DIR}/libvlc.dll" "${VLC_RUNTIME_DIR}/libvlccore.dll"
              "${VLC_RUNTIME_DIR}/vlc-cache-gen.exe"
        DESTINATION .)
foreach(p ${DFIPTV_VLC_PLUGINS})
    get_filename_component(_d "${p}" DIRECTORY)
    install(FILES "${VLC_RUNTIME_DIR}/plugins/${p}" DESTINATION "plugins/${_d}")
endforeach()
install(DIRECTORY ${CMAKE_SOURCE_DIR}/assets/ DESTINATION assets)
install(FILES ${CMAKE_SOURCE_DIR}/README.md ${CMAKE_SOURCE_DIR}/LICENSE DESTINATION .)

set(CPACK_PACKAGE_NAME "DFiptvPlayer")
set(CPACK_PACKAGE_VENDOR "DF")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
include(CPack)

# ---------------------------------------------------------------------------
# Installer (C++, no third-party tools)
#
#   dfiptv-setup  the setup wizard / uninstaller stub
#   dfiptv-pack   appends the staged dist folder to the stub, LZMS-compressed
#
# build.bat runs dfiptv-pack after staging; the result is
# dist\DFiptvPlayer-<version>-setup.exe.
# ---------------------------------------------------------------------------
add_executable(dfiptv-pack installer/src/pack.cpp)
target_link_libraries(dfiptv-pack PRIVATE Cabinet)

add_executable(dfiptv-setup WIN32 installer/src/setup.cpp installer/src/VlcRuntime.cpp installer/setup.rc)
target_link_libraries(dfiptv-setup PRIVATE Cabinet comctl32 shell32 ole32 uuid advapi32 winhttp bcrypt)
target_include_directories(dfiptv-setup PRIVATE ${DFIPTV_GEN_DIR})

foreach(tool dfiptv-pack dfiptv-setup)
    target_compile_definitions(${tool} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(${tool} PRIVATE /W4 /permissive- /utf-8)
    endif()
endforeach()
if(MSVC)
    # setup.rc embeds its own manifest.
    target_link_options(dfiptv-setup PRIVATE /MANIFEST:NO)
endif()

# Read by build.bat to name the installer.
file(WRITE "${CMAKE_BINARY_DIR}/version.txt" "${PROJECT_VERSION}")
