// Teste da lista branca de plugins (vlc/plugins.txt) e do embutimento do video.
//
//   1) EMBUTIDO: toca um MP4 local com libvlc_media_player_set_hwnd em uma janela
//      de teste. Falha se o VLC criar uma janela de topo propria ("VLC ...") ou
//      se nao houver nenhuma janela-filha dentro do host (o video deve ficar la).
//   2) FORMATOS: toca cada midia local e URL de rede por ate 25 s, esperando
//      >= 2 s de reproducao. Miniatura (PNG) nos casos de video.
//
// Uso: PluginCheck.exe <pasta das midias> <pasta de saida>
//   A libvlc.dll e a pasta plugins\ devem estar ao lado deste exe (como na
//   instalacao). Ver tests/player/README.txt.

#include <vlc/vlc.h>

#include <windows.h>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

const char* stateName(libvlc_state_t s) {
    switch (s) {
        case libvlc_NothingSpecial: return "NothingSpecial";
        case libvlc_Opening:        return "Opening";
        case libvlc_Buffering:      return "Buffering";
        case libvlc_Playing:        return "Playing";
        case libvlc_Paused:         return "Paused";
        case libvlc_Stopped:        return "Stopped";
        case libvlc_Ended:          return "Ended";
        case libvlc_Error:          return "Error";
    }
    return "?";
}

bool fileExists(const std::string& p) {
    return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void pumpMessages(std::chrono::milliseconds span) {
    const auto until = std::chrono::steady_clock::now() + span;
    while (std::chrono::steady_clock::now() < until) {
        MSG msg;
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// ---------------------------------------------------------------------------
// 1) Embutimento
// ---------------------------------------------------------------------------
struct Scan {
    DWORD pid = 0;
    int   topLevelVlc = 0;   // janelas de topo deste processo com "VLC" no titulo/classe
    int   children    = 0;   // janelas-filhas do host (onde o video deve estar)
};

BOOL CALLBACK scanTop(HWND h, LPARAM lp) {
    auto* s = reinterpret_cast<Scan*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != s->pid || !IsWindowVisible(h)) return TRUE;
    char title[256] = {}, cls[256] = {};
    GetWindowTextA(h, title, sizeof title);
    GetClassNameA(h, cls, sizeof cls);
    if (std::string(title).find("VLC") != std::string::npos ||
        std::string(cls).find("VLC") != std::string::npos)
        ++s->topLevelVlc;
    return TRUE;
}

BOOL CALLBACK countChild(HWND, LPARAM lp) {
    ++*reinterpret_cast<int*>(lp);
    return TRUE;
}

LRESULT CALLBACK hostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefWindowProcA(h, m, w, l);
}

bool runEmbedCase(libvlc_instance_t* vlc, const std::string& mediaDir, std::string& info) {
    WNDCLASSA wc{};
    wc.lpfnWndProc   = hostProc;
    wc.hInstance     = GetModuleHandleA(nullptr);
    wc.lpszClassName = "DFiptvHostTest";
    RegisterClassA(&wc);
    HWND host = CreateWindowExA(0, "DFiptvHostTest", "DFiptv host test",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 640, 360,
                                nullptr, nullptr, wc.hInstance, nullptr);
    libvlc_media_t* m = libvlc_media_new_path(vlc, (mediaDir + "\\sample.mp4").c_str());
    libvlc_media_player_t* mp = m ? libvlc_media_player_new_from_media(m) : nullptr;
    if (m) libvlc_media_release(m);
    if (!host || !mp) {
        info = "janela ou player nao criados";
        if (mp) libvlc_media_player_release(mp);
        if (host) DestroyWindow(host);
        return false;
    }

    libvlc_media_player_set_hwnd(mp, host);
    libvlc_media_player_play(mp);
    pumpMessages(std::chrono::seconds(7));

    Scan s;
    GetWindowThreadProcessId(host, &s.pid);
    EnumWindows(scanTop, reinterpret_cast<LPARAM>(&s));
    EnumChildWindows(host, countChild, reinterpret_cast<LPARAM>(&s.children));
    const libvlc_state_t state = libvlc_media_player_get_state(mp);
    const libvlc_time_t  t     = libvlc_media_player_get_time(mp);

    libvlc_media_player_stop(mp);
    libvlc_media_player_release(mp);
    DestroyWindow(host);

    info = std::string("estado=") + stateName(state) + " tempo=" + std::to_string(t) +
           "ms janelas-VLC-de-topo=" + std::to_string(s.topLevelVlc) +
           " filhas-do-app=" + std::to_string(s.children);
    return s.topLevelVlc == 0 && s.children > 0 && t > 0;
}

// ---------------------------------------------------------------------------
// 2) Formatos e protocolos
// ---------------------------------------------------------------------------
struct Case {
    const char* name;
    std::string target;     // nome dentro da pasta de midias, ou URL
    bool        location;   // true: URL
    bool        snapshot;   // tirar miniatura quando tocar
    bool        required;   // falha derruba o teste; senao so informa
};

bool runFormatCase(libvlc_instance_t* vlc, const Case& c, const std::string& mediaDir,
                   const std::string& outDir, std::string& info) {
    const std::string target = c.location ? c.target : mediaDir + "\\" + c.target;
    if (!c.location && !fileExists(target)) { info = "arquivo ausente: " + target; return false; }

    libvlc_media_t* m = c.location ? libvlc_media_new_location(vlc, target.c_str())
                                   : libvlc_media_new_path(vlc, target.c_str());
    if (!m) { info = "libvlc_media_new falhou"; return false; }
    if (c.location)
        libvlc_media_add_option(m, ":http-user-agent=Mozilla/5.0 (Windows NT 10.0; Win64; x64)");
    libvlc_media_player_t* mp = libvlc_media_player_new_from_media(m);
    libvlc_media_release(m);
    if (!mp) { info = "player nao criado"; return false; }

    libvlc_media_player_play(mp);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    bool ok = false;
    libvlc_time_t t = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        pumpMessages(std::chrono::milliseconds(250));
        if (libvlc_media_player_get_state(mp) == libvlc_Error) break;
        t = libvlc_media_player_get_time(mp);
        if (t >= 2000) { ok = true; break; }
    }
    info = std::string("estado=") + stateName(libvlc_media_player_get_state(mp)) +
           " tempo=" + std::to_string(t) + "ms";

    if (ok && c.snapshot) {
        const std::string snap = outDir + "\\" + c.name + ".png";
        DeleteFileA(snap.c_str());
        // Alguns streams so entregam o primeiro quadro depois de alguns segundos.
        int rc = -1;
        for (int i = 0; i < 16 && !fileExists(snap); ++i) {
            rc = libvlc_video_take_snapshot(mp, 0, snap.c_str(), 0, 0);
            if (rc == 0 && fileExists(snap)) break;
            pumpMessages(std::chrono::milliseconds(500));
        }
        if (rc != 0 || !fileExists(snap)) { info += " | miniatura FALHOU"; ok = false; }
        else info += " | miniatura OK";
    }

    libvlc_media_player_stop(mp);
    libvlc_media_player_release(mp);
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "uso: PluginCheck <pasta das midias> <pasta de saida>\n");
        return 2;
    }
    const std::string mediaDir = argv[1], outDir = argv[2];
    CreateDirectoryA(outDir.c_str(), nullptr);

    // Mesmas opcoes que o app passa a libVLC (sem interface, sem titulo).
    const char* opts[] = {"--no-video-title-show", "--no-osd", "--quiet", "--intf=dummy"};
    libvlc_instance_t* vlc = libvlc_new(4, opts);
    if (!vlc) { std::fprintf(stderr, "libvlc_new falhou (plugins em <pasta do exe>\\plugins)\n"); return 1; }

    int failedRequired = 0;
    std::printf("%-10s %-6s %s\n", "CASO", "RESULT", "DETALHE");

    {
        std::string info;
        const bool ok = runEmbedCase(vlc, mediaDir, info);
        std::printf("%-10s %-6s %s\n", "EMBUTIDO", ok ? "OK" : "FAIL", info.c_str());
        if (!ok) ++failedRequired;
    }

    const std::vector<Case> cases = {
        {"ts",       "sample.ts",   false, true,  true},
        {"mkv",      "sample.mkv",  false, true,  true},
        {"avi",      "sample.avi",  false, true,  true},
        {"mpg",      "sample.mpg",  false, true,  true},
        {"mp4",      "sample.mp4",  false, true,  true},
        {"mp3",      "sample.mp3",  false, false, true},
        {"aac",      "sample.aac",  false, false, true},
        {"HLS",      "https://test-streams.mux.dev/x36xhzz/x36xhzz.m3u8", true, true, true},
        {"DASH",     "https://dash.akamaized.net/akamai/bbb_30fps/bbb_30fps.mpd", true, true, true},
        {"HTTP-MP4", "https://filesamples.com/samples/video/mp4/sample_640x360.mp4", true, true, true},
        // Informativos: depende da rede; RTMP nao tem plugin neste pacote.
        {"RTSP",     "rtsp://wowzaec2demo.streamlock.net/vod/mp4:BigBuckBunny_115k.mp4", true, false, false},
        {"RTMP",     "rtmp://wowzaec2demo.streamlock.net/vod/mp4:BigBuckBunny_115k.mp4", true, false, false},
    };
    for (const auto& c : cases) {
        std::string info;
        const bool ok = runFormatCase(vlc, c, mediaDir, outDir, info);
        std::printf("%-10s %-6s %s\n", c.name, ok ? "OK" : (c.required ? "FAIL" : "info"), info.c_str());
        if (!ok && c.required) ++failedRequired;
    }

    libvlc_release(vlc);
    std::printf("\n%s (%d falhas obrigatorias)\n", failedRequired ? "REPROVADO" : "APROVADO", failedRequired);
    return failedRequired ? 1 : 0;
}
