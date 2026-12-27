// Harness da camada de player. Rodar com libvlc.dll e plugins\ ao lado do exe.
//   PlayerSmoke ui      <lista.m3u> <segundos>    trava a UI? mede open/tick+status/close
//   PlayerSmoke first   <lista.m3u> [segundos]    tempo ate cada canal ter imagem
//   PlayerSmoke sound   <4 tons, 1 curto, 1 HLS.m3u>   som emitido: volume, troca, mudo, reconexao, qualidade
//   PlayerSmoke tap     <4 tons, 1 curto, 1 HLS.m3u>   audio da legenda: canal certo, mudo, trocas, fechamentos, reconexao
//   PlayerSmoke net     <lista.m3u> [segundos]    mudancas de teto de qualidade ao longo do tempo
//   PlayerSmoke quality <lista.m3u>               qualidade ao mudar contagem e layout
//   PlayerSmoke load    <lista.m3u> <n> <teto> <hw 0|1>   custo de n copias do 1o canal
//   PlayerSmoke grid    <lista.m3u> <segundos> [qualidade 0-2] [cpu 0|1] [legenda 0|1]   custo da grade
//   PlayerSmoke options <lista.m3u>               troca qualidade e CPU/GPU com canais abertos
//   PlayerSmoke toggle  <lista.m3u> [canais]      placa -> CPU -> placa e trocas rapidas: tempo, imagem, canal preso
//   PlayerSmoke cycles  <lista.m3u> <ciclos>      abre, troca, recarrega e fecha; acusa player preso
//   PlayerSmoke crash   <lista.m3u> <pasta> <segundos>    uma rodada para contar quedas
//   PlayerSmoke loop    <lista.m3u> <pasta> <segundos>    recaptura sem parar, com cancelamentos
//   PlayerSmoke crashplay <lista.m3u> <segundos>          idem, com os canais tocando
//   PlayerSmoke thumbs  <lista.m3u> <pasta> [concorrencia, 0 = auto]
#include "ProcessAudio.h"
#include "player/AudioTap.h"
#include "player/MultiPlayer.h"
#include "player/ThumbnailService.h"
#ifndef BEFORE_GRID_OPTIONS
#include "player/VlcWaitFix.h"
#endif

#include <winsock2.h>
#include <windows.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace dfiptv;
using Clock = std::chrono::steady_clock;
using S = player::VlcPlayer::State;

namespace {

double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

std::vector<models::Channel> readM3u(const char* file) {
    std::vector<models::Channel> out;
    std::ifstream in(file);
    std::string line, name = "?";
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.find("#EXTINF") < 4) name = line.substr(line.rfind(',') + 1);
        else if (line.find("://") != std::string::npos && line[0] != '#') {
            models::Channel c;
            c.id = "h" + std::to_string(out.size());
            c.name = name;
            c.url = line;
            out.push_back(c);
        }
    }
    return out;
}

HWND makeWindow() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PlayerSmoke";
    RegisterClassW(&wc);
    return CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"PlayerSmoke", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           40, 40, 1280, 760, nullptr, nullptr, wc.hInstance, nullptr);
}

void pumpMessages() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}

struct Ui {
    HWND hwnd = makeWindow();
    std::unique_ptr<player::MultiPlayer> mp = std::make_unique<player::MultiPlayer>(hwnd);
    std::vector<double> frames;   // ms de place+tick+status, como a UI faz por quadro
    double worstPump = 0;
    Clock::time_point born = Clock::now();
    Ui() { ShowWindow(hwnd, SW_SHOWNOACTIVATE); }

    int shown() {
        int n = 0;
        for (HWND w = GetWindow(hwnd, GW_CHILD); w; w = GetWindow(w, GW_HWNDNEXT)) n += (GetWindowLongW(w, GWL_STYLE) & WS_VISIBLE) != 0;
        return n;
    }

    void frame() {
        auto p = Clock::now();
        pumpMessages();
        worstPump = std::max(worstPump, msSince(p));
        RECT r; GetClientRect(hwnd, &r);
        auto t = Clock::now();
        mp->place(0, 0, r.right, r.bottom);
        const int before = shown();
        auto k = Clock::now();
        mp->tick();
        if (msSince(k) > 5)
            std::printf("  tick lento: %.1f ms em t=%.1f s (janelas visiveis %d -> %d)\n", msSince(k),
                        msSince(born) / 1000, before, shown());
        volatile size_t n = mp->status().size(); (void)n;
        frames.push_back(msSince(t));
    }
    template <class Fn> bool until(double ms, Fn done) {
        for (auto t = Clock::now(); msSince(t) < ms;) {
            frame();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(12));
        }
        return false;
    }
    void run(double ms) { until(ms, [] { return false; }); }
    void report(const char* what) {
        auto v = frames;
        std::sort(v.begin(), v.end());
        if (v.empty()) return;
        double sum = 0; for (double x : v) sum += x;
        const auto over = [&](double lim) { return std::count_if(v.begin(), v.end(), [&](double x) { return x > lim; }); };
        std::printf("%s: quadros=%zu media=%.3f p99=%.2f MAX=%.2f ms | >5ms: %lld >100ms: %lld | travado no total %.0f ms | pior bombeamento %.1f ms\n",
                    what, v.size(), sum / v.size(), v[v.size() * 99 / 100], v.back(), (long long)over(5), (long long)over(100), sum, worstPump);
    }
    void dump() {
        for (const auto& s : mp->status()) {
            std::printf("  %-26.26s estado=%d video=%d teto=%d reconex=%d", s.name.c_str(), (int)s.state,
                        s.hasVideo, s.maxHeight, s.reconnects);
#ifndef OLD_API
            std::printf(" fila=%d fora=%d altura=%d", s.queued, s.offline, s.videoHeight);
#endif
            std::printf(" %s\n", s.error.c_str());
        }
    }
    int count(S st) { int n = 0; for (auto& s : mp->status()) n += s.state == st; return n; }
};

int testUi(const std::vector<models::Channel>& chans, int seconds) {
    Ui ui;
    ui.frame();
    ui.frames.clear();
    auto t = Clock::now();
    for (const auto& c : chans) ui.mp->open(c);
    std::printf("open() de %zu: %.1f ms\n", chans.size(), msSince(t));
    t = Clock::now();
    double firstPlay = -1; int maxOpening = 0;
    ui.until(seconds * 1000.0, [&] {
        const int opening = ui.count(S::Opening) + ui.count(S::Buffering);
        maxOpening = std::max(maxOpening, opening);
        if (firstPlay < 0 && ui.count(S::Playing) > 0) firstPlay = msSince(t);
        return false;
    });
    ui.report("tick+status");
    std::printf("1o tocando: %.0f ms | tocando no fim: %d | max abrindo/bufferizando juntos: %d\n", firstPlay, ui.count(S::Playing), maxOpening);
    ui.dump();
    t = Clock::now();
    ui.mp->close(chans[0].id);
    std::printf("close() de 1: %.1f ms\n", msSince(t));
    t = Clock::now();
    ui.mp.reset();
    std::printf("fechar o app com os demais (destrutor): %.0f ms\n", msSince(t));
    std::fflush(stdout);
    return 0;
}

// Audio entregue a legenda: o do canal selecionado, com o app mudo, sem reconectar ninguem.
int testTap(const std::vector<models::Channel>& chans) {
    const double freq[4] = {400, 700, 1100, 1700};
    ProcessAudio audio;
    if (!audio.start() || chans.size() < 6) { std::printf("sem captura de audio, ou lista curta\n"); return 2; }
    int bad = 0;
    const auto check = [&](bool ok, const char* what) { if (!ok) ++bad; std::printf("  %s %s\n", ok ? "ok   " : "FALHA", what); std::fflush(stdout); };
    auto& tap = player::AudioTap::instance();

    // Le de uma thread propria, como o motor.
    struct Reader {
        std::mutex mutex;
        std::vector<player::AudioBlock> blocks;
        std::atomic<bool> stop{false}, paused{false};
        std::atomic<int64_t> lastReturn{0};
        std::thread thread{[this] {
            std::vector<player::AudioBlock> got;
            while (!stop) {
                if (paused) { Sleep(5); continue; }
                got.clear();
                player::AudioTap::instance().read(got, std::chrono::milliseconds(200));
                lastReturn = player::AudioTap::now();
                std::lock_guard<std::mutex> l(mutex);
                for (auto& b : got) blocks.push_back(std::move(b));
            }
        }};
        ~Reader() { stop = true; thread.join(); }
        std::vector<player::AudioBlock> take() { std::lock_guard<std::mutex> l(mutex); return std::exchange(blocks, {}); }
    } ear;
    const auto tone = [](const player::AudioBlock& b, double f) {
        double re = 0, im = 0;
        for (size_t i = 0; i < b.mono.size(); ++i) {
            const double a = 2 * 3.14159265358979 * f * (double)i / b.rate;
            re += b.mono[i] * std::cos(a); im += b.mono[i] * std::sin(a);
        }
        return b.mono.empty() ? 0 : 2 * std::sqrt(re * re + im * im) / (double)b.mono.size();
    };
    const auto isTone = [&](const player::AudioBlock& b, int k) {
        for (int j = 0; j < 4; ++j) if (j != k && tone(b, freq[j]) >= tone(b, freq[k])) return false;
        return true;
    };
    const auto endOf = [](const player::AudioBlock& b) { return b.pts + 1000000LL * (int64_t)b.mono.size() / b.rate; };
    check(tap.available(), "plugin instalado");
    {
        Ui ui;
        for (int i = 0; i < 4; ++i) ui.mp->open(chans[i]);
        ui.until(30000, [&] { return ui.count(S::Playing) == 4; });
        ui.mp->select(chans[0].id);
        ui.run(3000);
        const double before = audio.rms(500);
        check(tap.source() == 0 && ear.take().empty(), "desligado nao entrega nada");
        ui.mp->setAudioTap(true);
        check(tap.source() != 0, "ligar ja numera a fonte");
        ui.run(3000);
        const double after = audio.rms(500);
        auto got = ear.take();
        std::printf("som ouvido: %.5f antes de ligar, %.5f depois; %zu blocos em 3 s\n", before, after, got.size());
        check(std::abs(after - before) < before * 0.02 && got.size() > 90, "ligar entrega e nao muda o som");
        const double full = got.empty() ? 0 : tone(got.back(), freq[0]);
        const int volume = ui.mp->volume();
        ui.mp->setMuted(true);
        ui.mp->setVolume(0);
        ui.run(1500);
        got = ear.take();
        const double silent = audio.rms(500), kept = got.empty() ? 0 : tone(got.back(), freq[0]);
        std::printf("mudo e volume 0: ouvido %.5f, entregue %.5f (antes %.5f)\n", silent, kept, full);
        check(silent < before * 0.02 && kept > full * 0.98 && kept < full * 1.02 && full > 0.001, "independe de volume e mudo");

        // Motor parado por 13 s: o som segue, ficam os ultimos 10 s e a perda vem marcada.
        ui.mp->setMuted(false);
        ui.mp->setVolume(volume);
        ui.run(1500);
        ear.paused = true;
        ui.run(500);
        ear.take();
        ui.run(13000);
        const double starving = audio.rms(500);
        const int64_t resumed = player::AudioTap::now();
        ear.paused = false;
        ui.run(150);
        got = ear.take();
        double kept_s = 0; int marks = 0;
        for (const auto& b : got) { kept_s += (double)b.mono.size() / b.rate; marks += b.restart; }
        const double newest = got.empty() ? -99 : (double)(endOf(got.back()) - resumed) / 1e6;
        std::printf("motor parado: som %.5f; voltou com %.2f s, %d marca, fim em %+.2f s de agora\n", starving, kept_s, marks, newest);
        check(std::abs(starving - before) < before * 0.02 && kept_s > 9.5 && kept_s < 10.4 && marks == 1 && got[0].restart && newest > 0,
              "motor parado descarta o mais antigo e nao segura o som");

        int wrong = 0, cuts = 0, late = 0, stale = 0, repeated = 0;
        std::map<unsigned, int> seen{{tap.source(), 0}};
        std::string selected = chans[0].id;
        for (int i = 0; i < 50; ++i) {   // trocas rapidas, algumas quase sem tempo de ouvir
            const int k = (i * 3 + 1) % 4;
            const bool same = chans[k].id == selected;
            const unsigned old = tap.source();
            ui.mp->select(selected = chans[k].id);
            const unsigned now = tap.source();
            if (same ? now != old : !seen.emplace(now, k).second || !now) ++repeated;
            ui.run(i % 5 == 0 ? 400 : 30 + i * 3 % 90);
            got = ear.take();
            bool first = true;
            for (const auto& b : got) {
                if (b.source != now) { stale += b.source != old; continue; }   // lido antes da troca
                wrong += !isTone(b, k);
                cuts += b.restart != (first && !same);
                first = false;
            }
            if (i % 5 == 0 && first) ++late;
        }
        std::printf("50 trocas: %d blocos do canal errado, %d de fonte desconhecida, %d marcas erradas, %d numeros repetidos, %d sem audio em 0,4 s\n",
                    wrong, stale, cuts, repeated, late);
        check(!wrong && !stale && !cuts && !repeated && !late, "troca de canal");
        int down = 0;
        for (const auto& s : ui.mp->status()) down += s.state != S::Playing || s.reconnects;
        check(!down, "ninguem reconectou");
        ui.mp->setAudioTap(false);
        const unsigned off = tap.source();
        ui.run(300);
        ear.take();
        ui.run(500);
        check(off == 0 && ear.take().empty(), "desligar para a entrega");
    }
    {   // read() em espera volta logo ao desligar, sem nada
        Ui ui;
        ui.mp->open(chans[0]);
        ui.mp->setAudioTap(true);   // sem tick(): nenhum audio chega
        ear.paused = true;
        Sleep(300);
        std::vector<player::AudioBlock> out;
        bool any = true;
        std::atomic<int64_t> back{0};
        std::thread waiting([&] { any = tap.read(out, std::chrono::seconds(5)); back = player::AudioTap::now(); });
        Sleep(200);
        const int64_t at = player::AudioTap::now();
        ui.mp->setAudioTap(false);
        waiting.join();
        std::printf("desligar com read() em espera: voltou em %.1f ms\n", (double)(back - at) / 1000);
        check(!any && out.empty() && back - at < 50000, "read() em espera volta com false");
        ear.paused = false;
    }
    {   // fechar o selecionado, fechar tudo e destruir o MultiPlayer, sempre com o modo ligado
        double worst = 0;
        int numbers = 0;
        for (int i = 0; i < 50; ++i) {
            Ui ui;
            ui.mp->setMuted(true);
            for (int k = 0; k < 3; ++k) ui.mp->open(chans[(i + k) % 4]);
            ui.mp->setAudioTap(true);
            ui.run(250 + i % 5 * 150);
            const unsigned was = tap.source();
            ui.mp->close(ui.mp->selectedId());
            numbers += tap.source() == was || !tap.source();
            if (i % 3 == 0) ui.run(50);
            if (i % 2) { ui.mp->closeAll(); numbers += tap.source() != 0; }
            const auto c = Clock::now();
            ui.mp.reset();
            numbers += tap.source() != 0;
            worst = std::max(worst, msSince(c));
        }
        std::printf("50 fechamentos com o modo ligado: pior %.0f ms, %d numeros de fonte errados\n", worst, numbers);
        check(!numbers && worst < 1100, "fechar com o modo ligado");
    }
    for (const bool hls : {false, true}) {   // reconexao (curto) e troca de qualidade, decodificador e recarregar
        Ui ui;
        ui.mp->setMuted(true);
        if (hls) ui.mp->open(chans[0]);   // com dois canais vale o teto da grade
        ui.mp->open(chans[hls ? 5 : 4]);
        ui.mp->setAudioTap(true);
        const unsigned source = tap.source();
        ear.take();
        int restarts = 0, broken = 0, other = 0, step = 0;
        int64_t next = 0;
        auto stepAt = Clock::now();
        ui.until(hls ? 28000 : 32000, [&] {
            for (const auto& b : ear.take()) {
                if (b.source != source) { ++other; continue; }
                restarts += b.restart;
                broken += !b.restart && std::llabs(b.pts - next) > 40000;
                next = endOf(b);
            }
            if (hls && step < 3 && msSince(stepAt) > 7000) {
                stepAt = Clock::now();
                if (step == 0) ui.mp->setGridQuality(player::MultiPlayer::GridQuality::High);
                if (step == 1) ui.mp->setDecoder(player::MultiPlayer::Decoder::Cpu);
                if (step == 2) ui.mp->reload(chans[5].id);
                ++step;
            }
            return false;
        });
        std::printf("%s: %d comecos marcados, %d saltos sem marca, %d de outra fonte\n",
                    hls ? "qualidade, CPU e recarregar" : "reconexao", restarts, broken, other);
        check(restarts >= 4 && !broken && !other && tap.source() == source && next > player::AudioTap::now() - 1500000,
              "volta a entregar, na mesma fonte e com o comeco marcado");
    }
    std::printf("AUDIO DA LEGENDA: %s\n", bad ? "REPROVADO" : "APROVADO");
    std::fflush(stdout);
    return bad;
}

// Tempo ate cada canal ter imagem, abrindo todos juntos.
int testFirst(const std::vector<models::Channel>& chans, int seconds) {
    Ui ui;
    std::map<std::string, double> at;
    for (const auto& c : chans) ui.mp->open(c);
    const auto t = Clock::now();
    ui.until(seconds * 1000.0, [&] {
        for (const auto& s : ui.mp->status()) if (s.hasVideo) at.try_emplace(s.name, msSince(t));
        return at.size() == chans.size();
    });
    for (const auto& c : chans) std::printf("%s: %s%.0f ms\n", c.name.c_str(), at.count(c.name) ? "imagem em " : "SEM IMAGEM ", at.count(c.name) ? at[c.name] : -1.0);
    std::fflush(stdout);
    return 0;
}

// Som realmente emitido. A lista traz 4 canais, cada um com um tom proprio
// (400, 700, 1100 e 1700 Hz), e um 5o opcional, curto (900 Hz), que termina e reconecta.
int testSound(const std::vector<models::Channel>& chans) {
    const double freq[4] = {400, 700, 1100, 1700};
    ProcessAudio audio;
    if (!audio.start() || chans.size() < 6) { std::printf("sem captura de audio, ou lista curta\n"); return 2; }
    int bad = 0;
    const auto check = [&](bool ok, const char* what) { if (!ok) ++bad; std::printf("  %s %s\n", ok ? "ok   " : "FALHA", what); };
    // Maior som em janelas de 40 ms: pega o instante alto que uma media esconderia.
    const auto peak = [&](Ui& ui, int ms) {
        double top = 0;
        ui.until(ms, [&] { top = std::max(top, audio.rms(40)); return false; });
        return top;
    };
    double low = 0;   // som no volume 40, a referencia do resto
    {
        Ui ui;
        ui.mp->setVolume(100);   // antes de haver canal: tem de valer
        for (int i = 0; i < 4; ++i) ui.mp->open(chans[i]);
        ui.until(30000, [&] { return ui.count(S::Playing) == 4; });
        ui.mp->select(chans[0].id);
        ui.until(10000, [&] { return audio.tone(freq[0], 200) > 0.0005; });   // o disco frio atrasa o primeiro som
        ui.run(1000);
        const double base = audio.tone(freq[0], 500);
        for (int vol : {50, 0, 40}) {
            ui.mp->setVolume(vol);
            ui.run(1500);
            const double t = audio.tone(freq[0], 500);
            std::printf("volume %3d: %.5f (%.1f%% do volume 100)\n", vol, t, base > 0 ? t / base * 100 : 0);
            check(vol == 0 ? t < base * 0.002 : t > base * 0.02 && t < base * 0.5, "volume");
        }
        low = audio.rms(500);
        double worst = 0, top = 0;
        int wrong = 0;
        for (int i = 0; i < 20; ++i) {
            const int k = (i * 3 + 1) % 4;
            ui.mp->select(chans[k].id);
            const auto t0 = Clock::now();
            const auto right = [&] {
                top = std::max(top, audio.rms(40));
                for (int j = 0; j < 4; ++j) {
                    const double t = audio.tone(freq[j], 200);
                    if (j == k ? t < low * 0.9 || t > low * 2 : t > low * 0.3) return false;
                }
                return true;
            };
            const bool ok = ui.until(2500, right);
            worst = std::max(worst, msSince(t0));
            top = std::max(top, peak(ui, 500));
            if (!ok || !right()) ++wrong;
        }
        std::printf("20 trocas no volume 40: %d erradas, pior tempo %.0f ms, maior som %.2fx\n", wrong, worst, top / low);
        check(wrong == 0, "so o selecionado soa, no mesmo volume");
        check(top < low * 2, "troca sem instante mais alto");
        ui.mp->setMuted(true);
        ui.run(1200);
        top = 0;
        for (int i = 0; i < 6; ++i) { ui.mp->select(chans[(i * 3 + 1) % 4].id); top = std::max(top, peak(ui, 500)); }
        ui.mp->close(chans[3].id);
        ui.mp->open(chans[3]);
        top = std::max(top, peak(ui, 4000));
        std::printf("mudo, trocando e abrindo canal: %.2fx\n", top / low);
        check(top < low * 0.1 && ui.mp->muted() && ui.mp->volume() == 40, "continua mudo");
        ui.mp->setMuted(false);
        ui.run(1200);
        const double back = audio.rms(300);
        check(back > low * 0.7 && back < low * 1.4, "sai do mudo no mesmo volume");
    }
    // Curto: termina a cada poucos segundos e reconecta. HLS: reabre ao trocar qualidade e decodificador.
    for (const bool hls : {false, true}) {
        for (const bool muted : {false, true}) {
            audio.clear();
            Ui ui;
            ui.mp->setVolume(40);
            ui.mp->setMuted(muted);
            if (hls) ui.mp->open(chans[0]);   // com dois canais vale o teto da grade
            ui.mp->open(chans[hls ? 5 : 4]);
            double top = 0;
            int returns = 0, step = 0, checked = 0;
            bool sounding = false;
            const auto t0 = Clock::now();
            auto stepAt = t0;
            ui.until(40000, [&] {
                const double r = audio.rms(40);
                top = std::max(top, r);
                if (!sounding && r > low * 0.5) { sounding = true; returns += !hls; }
                if (sounding && r < low * 0.05) sounding = false;
                // Reabrir um HLS local cala por so 20 a 50 ms: confere o som 3 s depois de cada troca.
                if (hls && checked < step && msSince(stepAt) > 3000) {
                    ++checked;
                    const double now = audio.rms(300);
                    returns += now > low * 0.7 && now < low * 1.4;
                }
                if (hls && step < 3 && msSince(stepAt) > 7000) {
                    stepAt = Clock::now();
                    if (step == 0) ui.mp->setGridQuality(player::MultiPlayer::GridQuality::High);
                    if (step == 1) ui.mp->setDecoder(player::MultiPlayer::Decoder::Cpu);
                    if (step == 2) ui.mp->reload(chans[5].id);
                    ++step;
                }
                return hls ? checked == 3 : !muted && returns >= 4;
            });
            std::printf("%s%s: voltou a soar %d vezes, maior som %.2fx\n",
                        hls ? "qualidade, CPU e recarregar" : "reconexao", muted ? " (mudo)" : "", returns, top / low);
            check(muted ? top < low * 0.1 : returns >= (hls ? 3 : 4), muted ? "continua mudo ao reabrir" : "som volta");
            if (!muted) check(top < low * 2, "reabre sem instante mais alto");
        }
    }
    std::printf("SOM: %s\n", bad ? "REPROVADO" : "APROVADO");
    std::fflush(stdout);
    return bad;
}

int testQuality(const std::vector<models::Channel>& chans) {
    Ui ui;
    const auto show = [&](const char* what, int ms) { ui.run(ms); std::printf("== %s\n", what); ui.dump(); std::fflush(stdout); };
    ui.mp->open(chans[0]);
    show("1 canal, 8 s", 8000);
    ui.mp->open(chans[1]);
    show("+1 canal (2), 14 s: o 1o NAO deve reabrir", 14000);
    ui.mp->setLayout(player::MultiPlayer::Layout::Tabs);
    show("Abas, 8 s: selecionado sobe para a melhor", 8000);
    ui.mp->setLayout(player::MultiPlayer::Layout::Grid);
    show("Grade, 16 s: volta a 480", 16000);
    return 0;
}

#ifndef OLD_API
// N copias do 1o canal da lista, com teto e decodificacao escolhidos: quanto custa cada faixa.
int testLoad(const models::Channel& ch, int n, int cap, bool hw) {
    HWND hwnd = makeWindow();
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    std::vector<std::unique_ptr<player::VlcPlayer>> players;
    int cols = 1; while (cols * cols < n) ++cols;
    for (int i = 0; i < n; ++i) {
        auto& p = players.emplace_back(std::make_unique<player::VlcPlayer>());
        p->attach(hwnd);
        p->setAudioEnabled(false);
        p->setBounds(i % cols * (1260 / cols), i / cols * (720 / cols), 1260 / cols - 2, 720 / cols - 2);
        player::VlcPlayer::Options o; o.maxHeight = cap; o.hwDecode = hw;
        p->play(ch.url, o);
        for (auto t = Clock::now(); msSince(t) < 400;) { pumpMessages(); Sleep(10); }
    }
    const auto cpu = [] {
        FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        const auto v = [](FILETIME f) { return (double)(((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e4; };
        return v(k) + v(u);
    };
    const auto spin = [&](double ms) {
        for (auto t = Clock::now(); msSince(t) < ms;) { pumpMessages(); for (auto& p : players) p->setVisible(p->hasVideo()); Sleep(15); }
    };
    spin(8000);
    const double c0 = cpu(); const auto t0 = Clock::now();
    spin(8000);
    const double pct = (cpu() - c0) / msSince(t0) * 100 / std::max(1u, std::thread::hardware_concurrency());
    int playing = 0; for (auto& p : players) playing += p->state() == S::Playing && p->hasVideo();
    std::printf("n=%d teto=%d hw=%d: tocando=%d altura=%d CPU total=%.1f%% (%.2f%% por stream)\n", n, cap, hw, playing, players[0]->videoHeight(), pct, pct / n);
    std::fflush(stdout);
    std::vector<player::VlcPlayer*> all; for (auto& p : players) { p->beginClose(); all.push_back(p.get()); }
    player::VlcPlayer::waitClosed(all, 4000);
    return 0;
}
#endif

// Uma linha por rodada, para comparar versoes: abre todos os canais e mede na segunda
// metade do tempo. A rede e a do computador inteiro.
int testGrid(const std::vector<models::Channel>& chans, int seconds, int quality, bool cpuDecoder, bool tapOn) {
    Ui ui;
    SetWindowPos(ui.hwnd, nullptr, 0, 0, 1920, 1060, SWP_NOACTIVATE | SWP_NOZORDER);
#ifndef BEFORE_GRID_OPTIONS
    ui.mp->setGridQuality(static_cast<player::MultiPlayer::GridQuality>(quality));
    ui.mp->setDecoder(cpuDecoder ? player::MultiPlayer::Decoder::Cpu : player::MultiPlayer::Decoder::Gpu);
#endif
    const auto cpuMs = [] {
        FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        const auto v = [](FILETIME f) { return (double)(((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e4; };
        return v(k) + v(u);
    };
    const auto received = [] {
        MIB_IF_TABLE2* table = nullptr;
        unsigned long long bytes = 0;
        if (GetIfTable2(&table) != NO_ERROR) return bytes;
        for (ULONG i = 0; i < table->NumEntries; ++i)
            if (table->Table[i].InterfaceAndOperStatusFlags.HardwareInterface) bytes += table->Table[i].InOctets;
        FreeMibTable(table);
        return bytes;
    };
    for (const auto& c : chans) ui.mp->open(c);
    // Legenda: le o audio do selecionado de outra thread, como o motor, e mede a folga.
    long long blocks = 0, gaps = 0, slackMs = 0, shortSlack = 0;
    std::atomic<bool> stopReader{false};
    std::thread reader([&] {
        std::vector<player::AudioBlock> got;
        while (tapOn && !stopReader) {
            got.clear();
            player::AudioTap::instance().read(got, std::chrono::milliseconds(100));
            for (const auto& b : got) {
                const long long slack = (b.pts - player::AudioTap::now()) / 1000;
                ++blocks; gaps += b.restart; slackMs += slack; shortSlack += slack < 1000;
            }
        }
    });
    ui.mp->setAudioTap(tapOn);
    const auto t0 = Clock::now();
    std::map<std::string, double> first, stalled;
    std::map<std::string, int> drops;
    std::map<std::string, bool> hadVideo;
    double last = 0;
    const auto watch = [&] {
        const double now = msSince(t0);
        for (const auto& s : ui.mp->status()) {
            if (s.hasVideo && !first.count(s.id)) first[s.id] = now;
            if (first.count(s.id) && s.state != S::Playing) stalled[s.id] += now - last;
            if (hadVideo[s.id] && !s.hasVideo) ++drops[s.id];
            hadVideo[s.id] = s.hasVideo;
        }
        last = now;
        return false;
    };
    ui.until(seconds * 500.0, watch);
    const double c0 = cpuMs(); const auto r0 = received(); const auto m0 = Clock::now();
    ui.until(seconds * 500.0, watch);
    const double ms = msSince(m0);
    const double cpu = (cpuMs() - c0) / ms * 100 / std::max(1u, std::thread::hardware_concurrency());
    const double mbps = (received() - r0) * 8.0 / 1000 / ms;
    PROCESS_MEMORY_COUNTERS pm{}; GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm);
    std::vector<double> times; double stall = 0; int reopened = 0, video = 0, gpu = 0;
    for (auto& [id, t] : first) times.push_back(t / 1000);
    for (auto& [id, t] : stalled) stall += t / 1000;
    for (auto& [id, n] : drops) reopened += n;
    std::sort(times.begin(), times.end());
    std::string heights;
    for (const auto& s : ui.mp->status()) {
        video += s.hasVideo;
        heights += " " + std::to_string(s.hasVideo ? s.videoHeight : 0);
#ifndef BEFORE_GRID_OPTIONS
        gpu += s.hasVideo && s.gpu;
#endif
    }
    std::printf("GRID cpu=%.1f%% rede=%.1fMbps mem=%zuMB imagem=%d/%zu gpu=%d mediana=%.1fs ultimo=%.1fs parado=%.1fs piscou=%d alturas=%s\n",
                cpu, mbps, (size_t)(pm.WorkingSetSize >> 20), video, chans.size(), gpu,
                times.empty() ? -1 : times[times.size() / 2], times.empty() ? -1 : times.back(), stall, reopened, heights.c_str());
    std::fflush(stdout);
    stopReader = true;
    reader.join();
    if (blocks) std::printf("LEGENDA blocos=%lld comecos=%lld folga media=%lld ms, abaixo de 1 s em %.1f%%\n", blocks, gaps,
                            slackMs / blocks, 100.0 * shortSlack / blocks);
    std::fflush(stdout);
    return 0;
}

// Cada passo imprime altura, GPU e quantos canais reabriram nele. Metade da lista abre
// so no penultimo passo: quem ja tocava nao pode reabrir.
#ifndef BEFORE_GRID_OPTIONS
int testOptions(const std::vector<models::Channel>& chans) {
    using MP = player::MultiPlayer;
    Ui ui;
    const auto step = [&](const char* what, int ms) {
        std::map<std::string, bool> had;
        int reopened = 0;
        ui.until(ms, [&] {
            for (const auto& s : ui.mp->status()) { reopened += had[s.id] && !s.hasVideo; had[s.id] = s.hasVideo; }
            return false;
        });
        std::printf("%-34s reabriram=%d |", what, reopened);
        for (const auto& s : ui.mp->status()) std::printf(" %d%s", s.hasVideo ? s.videoHeight : 0, s.hasVideo ? (s.gpu ? "g" : "c") : "");
        std::printf("\n"); std::fflush(stdout);
    };
    const size_t half = (chans.size() + 1) / 2;
    for (size_t i = 0; i < half; ++i) ui.mp->open(chans[i]);
    step("baixa, GPU", 9000);
    ui.mp->setGridQuality(MP::GridQuality::Medium); step("media", 9000);
    ui.mp->setGridQuality(MP::GridQuality::High);   step("alta", 9000);
    ui.mp->setGridQuality(MP::GridQuality::High);   step("alta de novo (nada muda)", 3000);
    ui.mp->setGridQuality(MP::GridQuality::Low);    step("baixa", 9000);
    ui.mp->setDecoder(MP::Decoder::Cpu);            step("CPU", 10000);
    ui.mp->setDecoder(MP::Decoder::Gpu);            step("GPU", 10000);
    ui.mp->setLayout(MP::Layout::Tabs); ui.run(900);
    ui.mp->setLayout(MP::Layout::Grid);             step("tela cheia por 0,9 s (nada muda)", 9000);
    ui.mp->setLayout(MP::Layout::Tabs);             step("tela cheia por 6 s (1 sobe)", 6000);
    ui.mp->setLayout(MP::Layout::Grid);             step("volta para a grade (1 desce)", 11000);
    for (size_t i = half; i < chans.size(); ++i) ui.mp->open(chans[i]);
    step("abre o resto (nada reabre)", 12000);
    return 0;
}
#endif

// Cada ciclo abre 6 canais, seleciona, recarrega, muda o layout, fecha dois e depois todos.
// Parar pode esperar a rede; quem nao termina em 60 s conta como preso.
int testCycles(const std::vector<models::Channel>& chans, int cycles) {
    int stuck = 0, played = 0, slow = 0;
    double worst = 0;
    std::srand(GetCurrentProcessId());
    for (int n = 0; n < cycles; ++n) {
        Ui ui;
        const auto at = [&](int i) { return chans[(n * 3 + i) % chans.size()]; };
        const auto pause = [&] { ui.run(300 + std::rand() % 1200); };
        for (int i = 0; i < 6; ++i) ui.mp->open(at(i));
        ui.run(2500 + std::rand() % 1500);
        ui.mp->select(at(1).id);  pause();
        ui.mp->reload(at(2).id);  pause();
        ui.mp->setLayout(player::MultiPlayer::Layout::Tabs); ui.mp->select(at(3).id); pause();
        ui.mp->setLayout(player::MultiPlayer::Layout::Grid); pause();
        ui.mp->close(at(0).id); ui.mp->close(at(4).id); pause();
        ui.mp->open(at(0)); pause();
        played += ui.count(S::Playing);
        const auto t = Clock::now();
        ui.mp->closeAll();
        const bool done = ui.until(60000, [&] { return ui.mp->closingCount() == 0; });
        const double ms = msSince(t);
        worst = std::max(worst, ms);
        slow += ms > 5000;
        if (!done) { ++stuck; std::printf("ciclo %d: player preso\n", n); }
        ui.mp.reset();
        std::fflush(stdout);
        DestroyWindow(ui.hwnd);
    }
    std::printf("CICLOS %d: presos=%d mais de 5 s=%d tocando em media=%.1f pior fechamento=%.0f ms\n", cycles, stuck, slow, played / (double)cycles, worst);
    std::fflush(stdout);
    return stuck ? 1 : 0;
}

// Troca de teto ao longo do tempo (rede lenta): imprime cada mudanca.
int testNetwork(const std::vector<models::Channel>& chans, int seconds) {
    Ui ui;
    for (const auto& c : chans) ui.mp->open(c);
    std::map<std::string, std::string> last;
    const auto t = Clock::now();
    double buffering = 0; auto prev = Clock::now();
    ui.until(seconds * 1000.0, [&] {
        for (const auto& s : ui.mp->status()) {
            if (s.state == S::Buffering) buffering += msSince(prev);
            const std::string now = "teto=" + std::to_string(s.maxHeight);
            if (last[s.id] != now) { last[s.id] = now; std::printf("%6.1f s %s %s (parado ate aqui %.1f s)\n", msSince(t) / 1000, s.name.c_str(), now.c_str(), buffering / 1000); std::fflush(stdout); }
        }
        prev = Clock::now();
        return false;
    });
    std::printf("fim: parado no total %.1f s de %d s\n", buffering / 1000, seconds);
    ui.dump();
    std::fflush(stdout);
    return 0;
}

int testThumbs(std::vector<models::Channel> chans, const char* dir, int conc) {
    player::ThumbnailService::Options o;
    o.dir = dir;
#ifdef OLD_API
    o.concurrency = conc ? conc : 12;
#else
    o.concurrency = conc;
#endif
    using T = player::ThumbnailService::State;
    auto svc = std::make_unique<player::ThumbnailService>(o);
    const auto t0 = Clock::now();
    for (auto it = chans.rbegin(); it != chans.rend(); ++it) svc->request(*it);
    std::vector<double> at(chans.size(), -1);
    size_t left = chans.size();
    std::vector<double> calls;
    while (left > 0 && msSince(t0) < 90000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        const auto c0 = Clock::now();
        for (size_t i = 0; i < chans.size(); ++i) {   // o que a UI faz por card e por quadro
            svc->request(chans[i]);
            const T st = svc->state(chans[i].id);
            svc->path(chans[i].id);
            if (at[i] < 0 && st != T::Pending && st != T::Running) { at[i] = msSince(t0); --left; }
        }
        calls.push_back(msSince(c0));
    }
    std::vector<double> done, all;
    int none = 0, failed = 0;
    for (size_t i = 0; i < chans.size(); ++i) {
        const T st = svc->state(chans[i].id);
        all.push_back(at[i] < 0 ? 90000 : at[i]);
        if (st == T::Done) done.push_back(at[i]); else if (st == T::NoVideo) ++none; else ++failed;
        std::printf("  %-28.28s %-7s %6.0f ms\n", chans[i].name.c_str(), st == T::Done ? "ok" : st == T::NoVideo ? "radio" : "falhou", at[i]);
    }
    std::sort(calls.begin(), calls.end());
    std::printf("UI por quadro (request+state+path dos %zu): mediana %.3f p99 %.2f pior %.2f ms\n", chans.size(),
                calls[calls.size() / 2], calls[calls.size() * 99 / 100], calls.back());
    std::sort(done.begin(), done.end()); std::sort(all.begin(), all.end());
    const auto pct = [](const std::vector<double>& v, double p) { return v.empty() ? -1.0 : v[std::min(v.size() - 1, (size_t)(p * v.size()))] / 1000; };
    std::printf("THUMBS de %zu: prontas=%zu radio=%d falhas=%d | 1a=%.1fs 50%%=%.1fs 90%%=%.1fs das prontas | resolvidos 50%%=%.1fs 90%%=%.1fs\n",
                chans.size(), done.size(), none, failed, pct(done, 0), pct(done, .5), pct(done, .9), pct(all, .5), pct(all, .9));
    svc->refresh(chans);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    int visible = 0; for (auto& c : chans) visible += !svc->path(c.id).empty();
    std::printf("durante refresh(): %d imagens ainda visiveis\n", visible);
    svc->cancel(chans[0].id);
    std::printf("apos cancel(): estado %d (0=Pending 2=Done 3=Failed)\n", (int)svc->state(chans[0].id));
    const auto c = Clock::now();
    svc.reset();
    std::printf("encerrar o servico no meio do refresh: %.0f ms\n", msSince(c));
    return 0;
}

// Uma rodada curta para contar quedas em repeticao: codigo de saida 0 = inteiro, 3 = queda.
LONG WINAPI onCrash(EXCEPTION_POINTERS* e) {
    std::printf("QUEDA %08lX thread %lu\n", e->ExceptionRecord->ExceptionCode, GetCurrentThreadId());
    CONTEXT ctx = *e->ContextRecord;
    for (int i = 0; i < 24 && ctx.Rip; ++i) {
        HMODULE m = nullptr;
        char name[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ctx.Rip, &m);
        if (m) GetModuleFileNameA(m, name, MAX_PATH);
        const char* base = strrchr(name, '\\');
        std::printf("  %s+%llX\n", base ? base + 1 : name, (unsigned long long)(ctx.Rip - (DWORD64)m));
        DWORD64 image = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr);
        if (!f) { ctx.Rip = *(DWORD64*)ctx.Rsp; ctx.Rsp += 8; continue; }   // funcao folha
        void* handler = nullptr; DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, f, &ctx, &handler, &frame, nullptr);
    }
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

int testCrash(const std::vector<models::Channel>& chans, const char* dir, int seconds) {
    player::ThumbnailService::Options o;
    o.dir = dir;
    o.concurrency = 24;
    int done = 0;
    double closing;
    {
        auto svc = std::make_unique<player::ThumbnailService>(o);
        svc->refresh(chans);
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        for (auto& c : chans) done += !svc->path(c.id).empty();
        const auto t = Clock::now();
        svc.reset();
        closing = msSince(t);
    }
    std::printf("inteiro: %d imagens, fechou em %.0f ms, gnutls carregado: %s\n", done, closing,
                GetModuleHandleA("libgnutls_plugin.dll") ? "SIM" : "nao");
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

// Recaptura a lista sem parar, com cancelamentos no meio: estressa captura e decodificacao.
int testLoop(const std::vector<models::Channel>& chans, const char* dir, int seconds) {
    player::ThumbnailService::Options o;
    o.dir = dir;
    o.concurrency = 24;
    auto svc = std::make_unique<player::ThumbnailService>(o);
    std::map<std::string, unsigned> seen;
    long long captures = 0;
    const auto t = Clock::now();
    for (int round = 0; msSince(t) < seconds * 1000.0; ++round) {
        svc->refresh(chans);
        const auto finished = [&] {
            return std::all_of(chans.begin(), chans.end(), [&](const auto& c) { return svc->version(c.id) != 0; });
        };
        for (int k = 0; k < 160 && (k < 40 || !finished()); ++k) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            for (auto& c : chans) {
                const unsigned v = svc->version(c.id);
                if (v != seen[c.id]) { seen[c.id] = v; ++captures; }
            }
            if (k % 8 == 3) svc->cancel(chans[(round * 7 + k) % chans.size()].id);
        }
    }
    const auto c = Clock::now();
    svc.reset();
    std::printf("inteiro: %lld capturas em %d s, fechou em %.0f ms, gnutls carregado: %s\n", captures, seconds, msSince(c),
                GetModuleHandleA("libgnutls_plugin.dll") ? "SIM" : "nao");
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

// Igual, com canais tocando em vez de miniaturas.
int testCrashPlay(const std::vector<models::Channel>& chans, int seconds) {
    int playing = 0;
    double closing;
    {
        Ui ui;
        for (const auto& c : chans) ui.mp->open(c);
        ui.run(seconds * 1000.0);
        playing = ui.count(S::Playing);
        const auto t = Clock::now();
        ui.mp.reset();
        closing = msSince(t);
    }
    std::printf("inteiro: %d tocando, fechou em %.0f ms\n", playing, closing);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

} // namespace

// Troca placa -> CPU com canais abertos, e liga/desliga rapido.
int testToggle(const std::vector<models::Channel>& chans, int n) {
    using D = player::MultiPlayer::Decoder;
    Ui ui; SetWindowPos(ui.hwnd, nullptr, 0, 0, 1920, 1060, SWP_NOACTIVATE | SWP_NOZORDER);
    ui.mp->setMuted(true);
    for (int i = 0; i < n; ++i) ui.mp->open(chans[i]);
    ui.until(40000, [&] { return ui.count(S::Playing) == n; });
    ui.mp->select(chans[n - 1].id);
    ui.run(4000);
    int bad = 0;
    const auto swap = [&](D to, const char* what) {
        const auto t0 = Clock::now(); ui.mp->setDecoder(to);
        double released = -1, heard = -1; int least = 99; std::map<std::string, double> gone, worst; std::string late;
        const bool ok = ui.until(60000, [&] {
            int playing = 0, right = 0;
            for (const auto& s : ui.mp->status()) {
                const bool good = s.state == S::Playing && s.hasVideo; playing += good;
                if (good) gone.erase(s.name); else { gone.try_emplace(s.name, msSince(t0)); worst[s.name] = std::max(worst[s.name], msSince(t0) - gone[s.name]); }
                if (good && s.gpu == (to == D::Gpu)) { ++right; if (s.selected && heard < 0) heard = msSince(t0); }
            }
            least = std::min(least, playing);
            if (released < 0 && ui.mp->gpuReleased()) released = msSince(t0);
            return right == n;
        });
        if (!ok) ++bad;
        std::printf("%s: %s em %.1f s; ouvido em %.1f s; placa solta em %.1f s; minimo com imagem %d/%d\n", what, ok ? "todos" : "NEM TODOS", msSince(t0) / 1000, heard / 1000, released / 1000, least, n);
        double sum = 0, top = 0; for (const auto& [k, v] : worst) { sum += v; top = std::max(top, v); }
        std::printf("   sem imagem por canal: media %.1f s, pior %.1f s\n", sum / n / 1000, top / 1000);
        for (const auto& s : ui.mp->status()) if (!(s.state == S::Playing && s.hasVideo && s.gpu == (to == D::Gpu))) std::printf("   falta %s: imagem=%d placa=%d reconex=%d\n", s.name.c_str(), s.hasVideo, s.gpu, s.reconnects);
        std::fflush(stdout);
    };
    swap(D::Cpu, "placa -> CPU"); swap(D::Gpu, "CPU -> placa");
    for (int i = 0; i < 12; ++i) { ui.mp->setDecoder(i % 2 ? D::Gpu : D::Cpu); ui.run(100 + i * 137 % 700); }
    swap(D::Cpu, "12 trocas rapidas, fim na CPU");
    int re = 0; for (const auto& s : ui.mp->status()) re += s.reconnects;
    std::printf("reconexoes por falha=%d -> %s\n", re, bad ? "REPROVADO" : "APROVADO"); std::fflush(stdout);
    return bad;
}

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("uso: ver o topo do arquivo\n"); return 2; }
    SetUnhandledExceptionFilter(onCrash);
#ifndef BEFORE_GRID_OPTIONS
    player::useNativeVlcWaits(LoadLibraryW(L"libvlccore.dll"));   // como o app; --vlc-original-waits desliga
#endif
    const std::string mode = argv[1];
    const auto chans = readM3u(argv[2]);
    if (chans.empty()) { std::printf("lista vazia\n"); return 2; }
    if (mode == "ui")      return testUi(chans, argc > 3 ? std::atoi(argv[3]) : 60);
    if (mode == "net")     return testNetwork(chans, argc > 3 ? std::atoi(argv[3]) : 60);
    if (mode == "toggle")  return testToggle(chans, argc > 3 ? std::atoi(argv[3]) : 16);
    if (mode == "tap")     return testTap(chans);
    if (mode == "sound")   return testSound(chans);
    if (mode == "first")   return testFirst(chans, argc > 3 ? std::atoi(argv[3]) : 20);
    if (mode == "quality") return testQuality(chans);
#ifndef OLD_API
    if (mode == "load" && argc > 5) return testLoad(chans[0], std::atoi(argv[3]), std::atoi(argv[4]), std::atoi(argv[5]) != 0);
#endif
#ifndef BEFORE_GRID_OPTIONS
    if (mode == "options") return testOptions(chans);
#endif
    if (mode == "cycles" && argc > 3) return testCycles(chans, std::atoi(argv[3]));
    if (mode == "grid" && argc > 3)
        return testGrid(chans, std::atoi(argv[3]), argc > 4 ? std::atoi(argv[4]) : 0, argc > 5 && std::atoi(argv[5]) != 0,
                        argc > 6 && std::atoi(argv[6]) != 0);
    if (mode == "crashplay" && argc > 3) return testCrashPlay(chans, std::atoi(argv[3]));
    if (mode == "loop" && argc > 4) return testLoop(chans, argv[3], std::atoi(argv[4]));
    if (mode == "crash" && argc > 4) return testCrash(chans, argv[3], std::atoi(argv[4]));
    if (mode == "thumbs" && argc > 3) return testThumbs(chans, argv[3], argc > 4 ? std::atoi(argv[4]) : 0);
    return 2;
}
