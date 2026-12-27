# Harness da camada de player, separado do build do app:
#   cmake -S tests/player -B <pasta fora do projeto> -G Ninja -DCMAKE_BUILD_TYPE=Release -DVLC_ROOT=<vlc-src>
# PLAYER_SRC aponta para outra copia de src/ quando se quer comparar versoes.
cmake_minimum_required(VERSION 3.21)
project(PlayerSmoke CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
set(PLAYER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../src" CACHE PATH "src/ a testar")
set(VLC_ROOT "" CACHE PATH "pasta do VLC com sdk/")
set(VLC_IMPLIB "${VLC_ROOT}/sdk/lib/libvlc.lib" CACHE FILEPATH "libvlc.lib; o de build/generated aceita DELAYLOAD, como no app")
option(BEFORE_GRID_OPTIONS "src/ anterior a 1.5.0, sem setGridQuality/setDecoder" OFF)
option(OLD_API "compilar contra a versao anterior (sem worker)" OFF)
add_executable(PlayerSmoke PlayerSmoke.cpp
    ${PLAYER_SRC}/core/Log.cpp ${PLAYER_SRC}/core/Util.cpp ${PLAYER_SRC}/core/Http.cpp
    $<$<NOT:$<BOOL:${OLD_API}>>:${CMAKE_CURRENT_SOURCE_DIR}/I18nStub.cpp>
    ${PLAYER_SRC}/player/MultiPlayer.cpp ${PLAYER_SRC}/player/VlcPlayer.cpp
    ${PLAYER_SRC}/player/VideoSurface.cpp ${PLAYER_SRC}/player/AudioTap.cpp ${PLAYER_SRC}/player/ThumbnailService.cpp
    $<$<NOT:$<BOOL:${BEFORE_GRID_OPTIONS}>>:${PLAYER_SRC}/player/VlcWaitFix.cpp>)
target_include_directories(PlayerSmoke PRIVATE ${PLAYER_SRC} ${VLC_ROOT}/sdk/include)
target_link_libraries(PlayerSmoke PRIVATE ${VLC_IMPLIB} winhttp iphlpapi psapi ws2_32 user32 gdi32
    shell32 shlwapi ole32 oleaut32 windowscodecs advapi32 crypt32)
target_compile_definitions(PlayerSmoke PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    $<$<BOOL:${OLD_API}>:OLD_API> $<$<BOOL:${BEFORE_GRID_OPTIONS}>:BEFORE_GRID_OPTIONS>)
target_compile_options(PlayerSmoke PRIVATE /W4 /permissive- /utf-8 /wd4100 /Zi)
target_link_options(PlayerSmoke PRIVATE /DEBUG /OPT:REF)
if(VLC_IMPLIB MATCHES "generated")
    target_link_options(PlayerSmoke PRIVATE /DELAYLOAD:libvlc.dll)
    target_link_libraries(PlayerSmoke PRIVATE delayimp)
endif()

add_executable(SoundCheck SoundCheck.cpp)
target_include_directories(SoundCheck PRIVATE ${VLC_ROOT}/sdk/include)
target_link_libraries(SoundCheck PRIVATE ${VLC_ROOT}/sdk/lib/libvlc.lib user32 ole32)
target_compile_definitions(SoundCheck PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(SoundCheck PRIVATE /W4 /permissive- /utf-8 /wd4100)

# O plugin do app, sem o recurso de versao. Copie para plugins/audio_filter ao lado do PlayerSmoke.
add_library(dfiptv_tap MODULE ${PLAYER_SRC}/player/AudioTapPlugin.cpp)
set_target_properties(dfiptv_tap PROPERTIES OUTPUT_NAME libdfiptv_tap_plugin PREFIX "")
target_include_directories(dfiptv_tap PRIVATE ${VLC_ROOT}/sdk/include/vlc/plugins)
target_link_libraries(dfiptv_tap PRIVATE ${VLC_ROOT}/sdk/lib/libvlccore.lib ws2_32)
target_compile_definitions(dfiptv_tap PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(dfiptv_tap PRIVATE /permissive /utf-8 /W3)
