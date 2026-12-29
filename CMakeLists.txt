cmake_minimum_required(VERSION 3.21)

project(DFiptvPlayer
        VERSION 1.10.0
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
# To update: change these four values together. The app, the installer and
# their checks all derive from here (generated/VlcVersion.h). Not cache
# variables, so an old build folder cannot keep the previous version.
# WARNING: the player has a fix made for this exact VLC version. Changing it
# means reviewing that fix first (ARQUITETURA.md, "Pinned libVLC version").
set(DFIPTV_VLC_VERSION    "3.0.24")
set(DFIPTV_VLC_7Z_SHA256  "1ed59c09152e78aff84663fa76efab26057716576db74332858810e5ef54ae1f")   # SDK, used by this build
set(DFIPTV_VLC_ZIP_SHA256 "fcf30850371ad10c9373cc4f0f4501e7dee49e3e9ae9f20c72fb2661a1ca6323")   # runtime, downloaded by setup
set(DFIPTV_VLC_ZIP_SIZE   82765861)
# Note: the .7z package is the one that carries sdk/include and sdk/lib; the
# .zip of the same version ships only the portable player.
FetchContent_Declare(vlc
    URL      https://download.videolan.org/pub/videolan/vlc/${DFIPTV_VLC_VERSION}/win64/vlc-${DFIPTV_VLC_VERSION}-win64.7z
    URL_HASH SHA256=${DFIPTV_VLC_7Z_SHA256}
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
# An old cache may still point to another version: stop instead of building with it.
file(STRINGS "${VLC_INCLUDE_DIR}/vlc/libvlc_version.h" _sdk REGEX "define LIBVLC_VERSION_(MAJOR|MINOR|REVISION) ")
string(REGEX MATCHALL "[0-9]+" _sdk "${_sdk}")
list(JOIN _sdk "." _sdk)
if(NOT _sdk STREQUAL DFIPTV_VLC_VERSION)
    message(FATAL_ERROR "libVLC ${_sdk} found in ${VLC_RUNTIME_DIR}, expected ${DFIPTV_VLC_VERSION}. Delete CMakeCache.txt.")
endif()
message(STATUS "libVLC runtime: ${VLC_RUNTIME_DIR}")

# The SDK's libvlc.lib comes from MinGW, a format that /DELAYLOAD silently
# ignores (LNK4199), so build a native import library from the
# functions libvlc.dll exports.
set(VLC_IMPLIB "${CMAKE_BINARY_DIR}/generated/libvlc.lib")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
execute_process(
    COMMAND "${CMAKE_LINKER}" /dump /nologo /exports "${VLC_RUNTIME_DIR}/libvlc.dll"
    OUTPUT_VARIABLE _exports RESULT_VARIABLE _dump_result)
string(REGEX MATCHALL "libvlc_[A-Za-z0-9_]+" _exports "${_exports}")
if(NOT _dump_result EQUAL 0 OR NOT _exports)
    message(FATAL_ERROR "could not list the functions of libvlc.dll")
endif()
list(JOIN _exports "\n" _exports)
file(WRITE "${CMAKE_BINARY_DIR}/generated/libvlc.def" "LIBRARY libvlc.dll\nEXPORTS\n${_exports}\n")
execute_process(
    COMMAND "${CMAKE_AR}" /nologo /machine:x64 /name:libvlc.dll "/def:${CMAKE_BINARY_DIR}/generated/libvlc.def" "/out:${VLC_IMPLIB}"
    RESULT_VARIABLE _implib_result OUTPUT_QUIET)
if(NOT _implib_result EQUAL 0)
    message(FATAL_ERROR "could not create ${VLC_IMPLIB}")
endif()

add_library(libvlc SHARED IMPORTED)
set_target_properties(libvlc PROPERTIES
    IMPORTED_LOCATION             "${VLC_RUNTIME_DIR}/libvlc.dll"
    IMPORTED_IMPLIB               "${VLC_IMPLIB}"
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
    src/core/I18n.cpp
    src/core/Log.cpp
    src/core/Util.cpp
    src/core/Http.cpp
    src/parser/M3uParser.cpp
    src/storage/Storage.cpp
    src/checker/ChannelChecker.cpp
    src/core/VlcLoader.cpp
    src/player/VlcPlayer.cpp
    src/player/VlcWaitFix.cpp
    src/player/VideoSurface.cpp
    src/player/PlaybackQueue.cpp
    src/player/MultiPlayer.cpp
    src/player/AudioTap.cpp
    src/subtitles/SubtitleService.cpp
    src/player/ThumbnailService.cpp
    src/ui/Theme.cpp
    src/ui/Fonts.cpp
    src/ui/ScriptText.cpp
    src/ui/TextureCache.cpp
    src/ui/MainView.cpp
    src/ui/SubtitleView.cpp
    src/ui/SubtitleLook.cpp
    src/ui/CaptionCanvas.cpp
    src/ui/SubtitleModels.cpp
    src/ui/SubtitleSpeech.cpp
    src/ui/PlaylistPanel.cpp
    src/ui/ChannelBrowser.cpp
    src/ui/FavoritesView.cpp)

# The version lives only in project() above. The .rc files and the manifests of
# the app and the installer get it from these generated files.
set(DFIPTV_GEN_DIR ${CMAKE_BINARY_DIR}/generated)
configure_file(res/Version.h.in         ${DFIPTV_GEN_DIR}/Version.h @ONLY)
configure_file(vlc/VlcVersion.h.in     ${DFIPTV_GEN_DIR}/VlcVersion.h @ONLY)
configure_file(res/app.manifest         ${DFIPTV_GEN_DIR}/app.gen.manifest @ONLY)
configure_file(installer/setup.manifest ${DFIPTV_GEN_DIR}/setup.gen.manifest @ONLY)

add_executable(DFiptvPlayer WIN32 ${DFIPTV_SOURCES} res/app.rc)

target_include_directories(DFiptvPlayer PRIVATE src ${DFIPTV_GEN_DIR})
# Release com sÃ­mbolos (PDB) para que um crash do usuÃ¡rio tenha pilha legÃ­vel.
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
    # src/core/VlcLoader loads libvlc.dll by full path before its first use.
    target_link_options(DFiptvPlayer PRIVATE /DELAYLOAD:libvlc.dll)
    target_link_libraries(DFiptvPlayer PRIVATE delayimp)
endif()

# Our own libVLC plugin: hands the decoded audio of a player to the app for the
# automatic subtitles. Not in vlc/plugins.txt, which lists only VLC's files.
add_library(dfiptv_tap MODULE src/player/AudioTapPlugin.cpp src/player/AudioTapPlugin.rc)
set_target_properties(dfiptv_tap PROPERTIES
    OUTPUT_NAME libdfiptv_tap_plugin PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tap)
target_include_directories(dfiptv_tap PRIVATE ${VLC_INCLUDE_DIR}/vlc/plugins ${DFIPTV_GEN_DIR})
target_link_libraries(dfiptv_tap PRIVATE ${VLC_SDK_LIB_DIR}/libvlccore.lib ws2_32)
target_compile_definitions(dfiptv_tap PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(dfiptv_tap PRIVATE /permissive /utf-8 /W3)
add_dependencies(DFiptvPlayer dfiptv_tap)

# Automatic subtitles: a separate process, so a fault in the speech libraries or
# in the graphics card does not take the player down. It loads the downloaded
# DLLs by itself. Always /MT: it must open without the VC runtime to say what is missing.
add_executable(dfiptv-legenda src/subtitles/helper/Main.cpp res/legenda.rc res/legenda.manifest)
target_link_libraries(dfiptv-legenda PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(dfiptv-legenda PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(dfiptv-legenda PRIVATE ${DFIPTV_GEN_DIR})
target_compile_definitions(dfiptv-legenda PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(dfiptv-legenda PRIVATE /W4 /permissive- /utf-8)
add_dependencies(DFiptvPlayer dfiptv-legenda)

# ---------------------------------------------------------------------------
# Staging / install
# ---------------------------------------------------------------------------
add_custom_command(TARGET DFiptvPlayer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:DFiptvPlayer>/assets
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/licenses $<TARGET_FILE_DIR:DFiptvPlayer>/licenses)

# --- VLC plugin whitelist -----------------------------------------------------
# vlc/plugins.txt is the only list of libVLC plugins the app uses. The same list
# is baked into the installer (generated header) and copied for development
# builds, so both ship exactly the same plugins.
set(DFIPTV_VLC_PLUGIN_LIST ${CMAKE_SOURCE_DIR}/vlc/plugins.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DFIPTV_VLC_PLUGIN_LIST})
file(STRINGS ${DFIPTV_VLC_PLUGIN_LIST} DFIPTV_VLC_RAW)
set(DFIPTV_VLC_PLUGINS "")   # those this VLC version has, copied for development builds
set(_plugin_rows "")
foreach(line IN LISTS DFIPTV_VLC_RAW)
    string(REGEX REPLACE "#.*$" "" line "${line}")
    string(STRIP "${line}" line)
    if(line MATCHES "\\.dll$")
        string(REPLACE "\\" "/" line "${line}")
        set(_optional false)
        if(line MATCHES "^\\?")   # "?" = optional: VLC may drop it in a newer version
            set(_optional true)
            string(SUBSTRING "${line}" 1 -1 line)
        endif()
        string(APPEND _plugin_rows "    {\"${line}\", ${_optional}},\n")
        if(EXISTS "${VLC_RUNTIME_DIR}/plugins/${line}")
            list(APPEND DFIPTV_VLC_PLUGINS "${line}")
        elseif(NOT _optional)
            message(FATAL_ERROR "vlc/plugins.txt: VLC ${DFIPTV_VLC_VERSION} has no ${line}")
        endif()
    endif()
endforeach()
list(LENGTH DFIPTV_VLC_PLUGINS DFIPTV_VLC_PLUGIN_COUNT)
message(STATUS "libVLC plugin whitelist: ${DFIPTV_VLC_PLUGIN_COUNT} plugins")

set(_hdr "// Generated by CMake from vlc/plugins.txt. Do not edit.\n#pragma once\nnamespace dfiptv::setup {\nstruct VlcPlugin { const char* path; bool optional; };\ninline constexpr VlcPlugin kVlcPlugins[] = {\n${_plugin_rows}};\n} // namespace dfiptv::setup\n")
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
            $<TARGET_FILE:dfiptv_tap> $<TARGET_FILE_DIR:DFiptvPlayer>/plugins/audio_filter/libdfiptv_tap_plugin.dll
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_RUNTIME_DIR}/vlc-cache-gen.exe" $<TARGET_FILE_DIR:DFiptvPlayer>
    # Without plugins/plugins.dat libVLC loads every plugin DLL to index them on
    # each start (4-8 s against ~0.5 s with the cache). Built from the staged copy.
    COMMAND "${VLC_RUNTIME_DIR}/vlc-cache-gen.exe" $<TARGET_FILE_DIR:DFiptvPlayer>/plugins
    COMMENT "Staging libVLC runtime (${DFIPTV_VLC_PLUGIN_COUNT} plugins)")

install(TARGETS DFiptvPlayer dfiptv-legenda RUNTIME DESTINATION .)
install(FILES "${VLC_RUNTIME_DIR}/libvlc.dll" "${VLC_RUNTIME_DIR}/libvlccore.dll"
              "${VLC_RUNTIME_DIR}/vlc-cache-gen.exe"
        DESTINATION .)
foreach(p ${DFIPTV_VLC_PLUGINS})
    get_filename_component(_d "${p}" DIRECTORY)
    install(FILES "${VLC_RUNTIME_DIR}/plugins/${p}" DESTINATION "plugins/${_d}")
endforeach()
install(FILES $<TARGET_FILE:dfiptv_tap> DESTINATION plugins/audio_filter)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/assets/ DESTINATION assets)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/licenses/ DESTINATION licenses)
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

add_executable(dfiptv-setup WIN32 installer/src/setup.cpp installer/src/VlcRuntime.cpp
    installer/src/VlcPackage.cpp installer/src/SubtitlePack.cpp installer/setup.rc)
option(DFIPTV_SETUP_TEST "Setup for tests: the subtitles package comes from a local server" OFF)
if(DFIPTV_SETUP_TEST)
    target_compile_definitions(dfiptv-setup PRIVATE DFIPTV_SETUP_TEST _CRT_SECURE_NO_WARNINGS)
endif()
target_link_libraries(dfiptv-setup PRIVATE Cabinet comctl32 shell32 ole32 uuid advapi32 winhttp bcrypt)
target_include_directories(dfiptv-setup PRIVATE src ${DFIPTV_GEN_DIR})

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
