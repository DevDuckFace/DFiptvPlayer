// Confere se SAI SOM de verdade em cada midia, com que decodificador, se a GPU esta
// em uso e se o video fica dentro da janela. Mudo reprova (codigo de saida 1).
//
// Decodificar nao basta: sem resampler em vlc/plugins.txt o VLC decodificava 44,1 kHz
// e nada saia numa placa de 48 kHz, e o PluginCheck aprovava.
//
// Uso: SoundCheck.exe [--modulos] <midia ou URL>...   (libvlc.dll e plugins\ ao lado)
//   --modulos: lista os modulos do VLC usados ("USA") e os pedidos sem nenhum
//   candidato ("FALTA"). Rode com o pacote VLC completo e com a nossa lista e
//   compare os "USA": o que so aparece no completo e candidato a entrar na lista.
#include "ProcessAudio.h"

#include <vlc/vlc.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

static std::mutex            g_mutex;
static std::string           g_decoders, g_hw;
static std::set<std::string> g_modules;

static void onLog(void*, int, const libvlc_log_t*, const char* fmt, va_list args) {
    char line[700];
    vsnprintf(line, sizeof line, fmt, args);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (const char* m = strstr(line, " module \""); m && !strncmp(line, "using ", 6)) {
        const std::string what(line + 6, (size_t)(m - line - 6)), name(m + 9, strcspn(m + 9, "\""));
        g_modules.insert("USA   " + what + ": " + name);
        if (what == "audio decoder" || what == "video decoder")
            if (g_decoders.find(name) == std::string::npos) g_decoders += (g_decoders.empty() ? "" : "+") + name;
        if (what == "hw decoder") g_hw = name;
    } else if (!strncmp(line, "no ", 3) && strstr(line, " modules")) {
        g_modules.insert("FALTA " + std::string(line + 3, strcspn(line + 3, "\r\n")).substr(0, (size_t)(strstr(line, " modules") - line - 3)));
    }
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    ProcessAudio audio;
    if (!audio.start()) { std::printf("sem captura de audio por processo neste Windows\n"); return 2; }
    HWND window = CreateWindowExA(WS_EX_NOACTIVATE, "STATIC", "SoundCheck", WS_OVERLAPPEDWINDOW, 60, 60, 480, 300, 0, 0, 0, 0);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    const char* args[] = {"--intf=dummy", "--no-video-title-show"};
    libvlc_instance_t* vlc = libvlc_new(2, args);
    if (!vlc) return 2;
    libvlc_log_set(vlc, onLog, nullptr);
    std::printf("libVLC %s\n", libvlc_get_version());

    bool listModules = false;
    int muted = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--modulos")) { listModules = true; continue; }
        { std::lock_guard<std::mutex> lock(g_mutex); g_decoders.clear(); g_hw.clear(); }
        const bool url = strstr(argv[i], "://") != nullptr;
        libvlc_media_t* media = url ? libvlc_media_new_location(vlc, argv[i]) : libvlc_media_new_path(vlc, argv[i]);
        libvlc_media_player_t* mp = libvlc_media_player_new_from_media(media);
        libvlc_media_player_set_hwnd(mp, window);
        audio.clear();
        libvlc_media_player_play(mp);
        double level = 0;
        bool embedded = false;
        for (const ULONGLONG t = GetTickCount64(); GetTickCount64() - t < (url ? 15000u : 6000u);) {
            MSG m;
            while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
            Sleep(40);
            level = std::max(level, audio.rms(400));
            embedded |= GetWindow(window, GW_CHILD) != nullptr;
            if (level > 0.003 && GetTickCount64() - t > 2500) break;
            if (libvlc_media_player_get_state(mp) > libvlc_Stopped) break;
        }
        {
            unsigned w = 0, h = 0, channels = 0, rate = 0;
            libvlc_video_get_size(mp, 0, &w, &h);
            libvlc_media_track_t** tracks = nullptr;
            const unsigned n = libvlc_media_tracks_get(media, &tracks);
            for (unsigned k = 0; k < n; ++k)
                if (tracks[k]->i_type == libvlc_track_audio) { channels = tracks[k]->audio->i_channels; rate = tracks[k]->audio->i_rate; }
            if (n) libvlc_media_tracks_release(tracks, n);
            const bool ok = level > 0.003;
            muted += !ok;
            const char* a = strrchr(argv[i], '\\');
            const char* b = strrchr(argv[i], '/');
            const char* name = std::max(a, b) ? std::max(a, b) + 1 : argv[i];
            std::lock_guard<std::mutex> lock(g_mutex);
            std::printf("%-5s %-24.24s %6u Hz %u canais  som=%.4f  %-16s gpu=%-8s %ux%u%s\n", ok ? "OK" : "MUDO", name, rate,
                        channels, level, g_decoders.c_str(), g_hw.empty() ? "-" : g_hw.c_str(), w, h,
                        w && !embedded ? "  FORA DA JANELA" : "");
        }
        libvlc_media_player_stop(mp);
        libvlc_media_player_release(mp);
        libvlc_media_release(media);
    }
    if (listModules) for (const auto& m : g_modules) std::printf("%s\n", m.c_str());
    std::printf("%s\n", muted ? "REPROVADO" : "APROVADO");
    TerminateProcess(GetCurrentProcess(), muted ? 1 : 0);
}
