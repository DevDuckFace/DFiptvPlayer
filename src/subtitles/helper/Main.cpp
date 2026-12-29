// dfiptv-legenda.exe: ouve o canal e devolve as frases. Só o app o abre (SubtitleService.cpp),
// e ele termina quando o cano fecha. Fica separado para que um defeito nas bibliotecas de fala ou
// na placa não derrube o player, e para que desligar devolva toda a memória.
//
// Nada de fala ou texto vai para disco ou log, nem sai deste PC: só para o app, pelo cano, e para o
// servidor de tradução (Server.h).

#include "../CaptureFilter.h"
#include "../Language.h"
#include "../ModelFile.h"
#include "../Pages.h"
#include "../Protocol.h"
#include "GpuMemory.h"
#include "ChunkSpeech.h"
#include "NemoPieces.h"
#include "Resampler.h"
#include "Speech.h"
#include "TinySpeech.h"
#include "Translator.h"
#include "Trial.h"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>

using namespace dfiptv::subtitles;

namespace {

HANDLE g_out = nullptr;

void send(Packer p) {
    static std::mutex one;   // as threads de fala e de tradução escrevem
    std::lock_guard lock(one);
    if (!p.send(g_out)) ExitProcess(0);   // o app fechou
}

// A placa em uso ("" = sem memória própria, ou não se sabe), o que o Vulkan dizia haver livre nela
// antes de abrirmos algo, e o tamanho dos modelos que ficam em servidores.
std::wstring g_gpu;
uint64_t     g_budget = 0, g_served = 0;

std::optional<uint64_t> freeNow() { return g_gpu.empty() ? std::nullopt : freeDedicated(g_gpu); }

// O que deixar livre para os vídeos. O servidor só enxerga o próprio orçamento (GpuMemory.h): a
// diferença para o que há de verdade entra na sobra.
uint64_t marginMb() {
    const auto real = freeNow();
    return 256 + (real && g_budget > *real ? (g_budget - *real) >> 20 : 0);
}

void tellMode(const std::string& who, Place place, bool opened) {
    static constexpr const char* kWhere[] = {"na placa", "na placa e na RAM", "so no processador e na RAM"};
    send(Packer(Msg::Mode).put(place != Place::Gpu).put(who + (opened ? ": aberto " : ": abrindo ") + kWhere[int(place)]));
}

void report(const Failure& e) {
    std::string key = e.key;
    if (key == "subtitles.error.crashed") {
        // O servidor não diz por que parou. Se nem daria para abri-lo de novo na placa, foi a memória.
        Server::stopAll();
        Sleep(500);   // o Windows leva um instante para contar a memória devolvida
        if (const auto free = freeNow(); free && *free < g_served + (uint64_t(500) << 20)) key = "subtitles.error.memory";
    }
    send(Packer(Msg::Fail).put(key).put(std::string(e.what())));
}

// O que chega do app, lido numa thread própria para nunca segurar quem envia.
class Inbox {
public:
    explicit Inbox(HANDLE pipe) {
        std::thread([this, pipe] {
            for (Message m; Message::read(pipe, m);) {
                { std::lock_guard lock(m_mutex); m_queue.push_back(std::move(m)); }
                m_ready.notify_one();
            }
            ExitProcess(0);   // o app fechou ou desligou a legenda
        }).detach();
    }
    std::deque<Message> take(std::chrono::milliseconds wait) {
        std::unique_lock lock(m_mutex);
        m_ready.wait_for(lock, wait, [&] { return !m_queue.empty(); });
        return std::exchange(m_queue, {});
    }

private:
    std::mutex              m_mutex;
    std::condition_variable m_ready;
    std::deque<Message>     m_queue;
};

// Traduz numa thread própria, para a fala nunca esperar. Do que está sendo falado, só interessa a
// versão mais nova; do que já fechou, no máximo as três últimas frases, para não acumular atraso.
class TranslationQueue {
public:
    explicit TranslationQueue(Translator& translator) : m_translator(translator) {
        std::thread([this] {
            try {
                work();
            } catch (const Failure& e) {
                report(e);
                ExitProcess(1);
            }
        }).detach();
    }
    void add(SourcePhrase s) {
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(m_mutex);
            if (m_partial && m_partial->phrase <= s.phrase) m_partial.reset();
            if (s.final) m_finals.push_back({std::move(s), now});
            else m_partial = std::move(s);
            // Atrasou: quem espera há mais tempo cede a vez à fala atual.
            while (m_finals.size() > 3 || (m_finals.size() > 1 && now - m_finals.front().second > std::chrono::seconds(2))) {
                m_finals.pop_front();
                ++m_dropped;
            }
        }
        m_ready.notify_one();
    }
    uint64_t dropped() const { return m_dropped; }   // frases que ficaram sem tradução
    void clear() {   // outro canal ou outro idioma
        std::lock_guard lock(m_mutex);
        ++m_round;
        m_finals.clear();
        m_partial.reset();
    }

private:
    void work() {
        int pagesRound = 0;
        for (Pages pages;;) {
            SourcePhrase s;
            int round;
            {
                std::unique_lock lock(m_mutex);
                m_ready.wait(lock, [&] { return !m_finals.empty() || m_partial; });
                round = m_round;
                if (!m_finals.empty()) { s = std::move(m_finals.front().first); m_finals.pop_front(); }
                else { s = std::move(*m_partial); m_partial.reset(); }
            }
            // Outro idioma no meio da frase: continuar do que já apareceu a manteria no idioma antigo.
            if (round != pagesRound) {
                pages = {};
                pagesRound = round;
            }
            const std::string text = m_translator.translate(s.text, s.target, pages.shown(s.phrase), [&] { return round != m_round; });
            // Resposta muito maior que a fala é conversa do modelo, não tradução.
            if (text.empty() || columnsOf(text) > 40 + 3 * columnsOf(s.text)) continue;
            std::lock_guard lock(m_mutex);
            if (round != m_round) continue;
            for (const auto& u : pages.add(s, text)) send(pack(u));
        }
    }

    Translator&                 m_translator;
    std::mutex                  m_mutex;
    std::condition_variable     m_ready;
    std::deque<std::pair<SourcePhrase, std::chrono::steady_clock::time_point>> m_finals;
    std::optional<SourcePhrase> m_partial;
    std::atomic<int>            m_round = 0;
    std::atomic<uint64_t>       m_dropped = 0;
};

// Um canal de cada vez: áudio entra, frases saem.
class Listener {
public:
    Listener(Ear& speech, TranslationQueue& translations) : m_speech(speech), m_translations(translations) {}

    void setTarget(const std::string& language) {
        m_target = language;
        m_speech.setTarget(language);
        m_translations.clear();
    }

    void setSound(int volume, bool cutBackground) { m_filter.set(volume, cutBackground); }

    void hear(const AudioBlock& b) {
        if (b.source != m_source) {
            m_source = b.source;
            m_translations.clear();
            m_language.reset();
            m_spoken.clear();
            restart();
        } else if (b.restart && m_speech.isOpen()) {
            // Faltou um pedaço do som. Reabrir faria o modelo perder também as palavras seguintes:
            // um instante de silêncio fecha a frase e mantém o fluxo.
            const int64_t before = total();
            m_audio.insert(m_audio.end(), size_t(2 * kStep), 0.f);
            m_loose.resize(m_audio.size());
            feed(before);
        }
        if (!m_resampler || m_resampler->rate() != b.rate) m_resampler.emplace(b.rate);
        if (!m_speech.isOpen()) open(total());
        m_clock.push_back({total(), b.pts});
        const int64_t before = total();
        m_resampler->push(b.mono, m_audio);
        const size_t old = m_loose.size();
        m_loose.resize(m_audio.size());
        m_filter.run(m_audio.data() + old, m_loose.data() + old, m_audio.size() - old);   // só o som novo: o guardado já foi tratado
        feed(before);
        if (m_audio.size() > 14 * kRate) {   // guarda 12 s, para ouvir de novo ao fixar o idioma
            m_audioStart += 2 * kRate;
            m_audio.erase(m_audio.begin(), m_audio.begin() + 2 * kRate);
            m_loose.erase(m_loose.begin(), m_loose.begin() + 2 * kRate);
        }
        while (m_clock.size() > 1 && m_clock[1].first <= m_audioStart) m_clock.pop_front();
    }
    void poll() { if (m_speech.isOpen()) drain(); }   // respostas que ficaram prontas sem som novo

private:
    static constexpr int64_t kRate = Resampler::kRate, kStep = kRate * 320 / 1000;

    int64_t total() const { return m_audioStart + int64_t(m_audio.size()); }

    void restart() {
        m_speech.close();
        m_splitter.reset();
        m_resampler.reset();
        m_audio.clear();
        m_loose.clear();
        m_filter.reset();
        m_clock.clear();
        ++m_phrase;
    }
    void open(int64_t from) {
        static const std::map<std::string, const char*> kLocales = {
            {"pt", "pt-BR"}, {"en", "en-US"}, {"es", "es-ES"}, {"fr", "fr-FR"}, {"de", "de-DE"},
            {"it", "it-IT"}, {"tr", "tr-TR"}, {"ru", "ru-RU"}, {"zh", "zh-CN"}};
        const auto locale = kLocales.find(m_language.locked());
        m_speech.open(locale == kLocales.end() ? "auto" : locale->second);
        m_streamStart = from;
        ++m_opened;
    }

    // Passa ao modelo o áudio guardado a partir de `at`, num passo de cada vez: a hora das palavras
    // vem de quando cada uma aparece.
    void feed(int64_t at) {
        const int opened = m_opened;
        while (at < total() && opened == m_opened) {   // se drain() reabriu, já passou tudo de novo
            const int64_t n = std::min(kStep, total() - at);
            const float* samples = m_audio.data() + (at - m_audioStart);
            if (m_filter.active()) m_speech.push(samples, m_loose.data() + (at - m_audioStart), size_t(n));
            else m_speech.push(samples, size_t(n));
            at += n;
            drain();
        }
    }
    void drain() {
        const int opened = m_opened;
        for (Heard h; opened == m_opened && m_speech.next(h);) {
            bool changed = false;
            int64_t shownMs = 0;
            for (const Piece& piece : h.units.empty() ? m_splitter.update(withoutUnknown(h.text), h.nowMs, h.final, m_speech.byPhrase()) : m_splitter.update(h.units, h.final)) {
                if (piece.units.empty()) continue;
                const std::string text = textOf(piece.units);
                if (piece.final) {
                    changed |= !m_speech.sureOfLanguage() && m_language.add(text, h.language);
                    shownMs = piece.units.back().start;
                }
                show(piece, text, h.language);
                if (piece.final) ++m_phrase;
            }
            if (!changed || m_speech.byPhrase()) continue;
            // Idioma novo: ouve de novo, já com ele fixo. Começa 4 s antes, porque sem contexto o
            // modelo perde as primeiras palavras, e no mesmo compasso, para as horas baterem.
            const int64_t shown = m_streamStart + shownMs * kRate / 1000;
            int64_t steps = std::max<int64_t>(0, (shown - 4 * kRate - m_streamStart) / kStep);
            while (m_streamStart + steps * kStep < m_audioStart) ++steps;
            const int64_t from = m_streamStart + steps * kStep;
            m_splitter.reset((shown - from) * 1000 / kRate);
            open(from);
            feed(from);
        }
    }

    // Quando se ouve o instante `ms` do fluxo.
    int64_t heardAt(int64_t ms) const {
        const int64_t sample = m_streamStart + ms * kRate / 1000;
        auto it = std::upper_bound(m_clock.begin(), m_clock.end(), sample, [](int64_t s, const auto& c) { return s < c.first; });
        if (it != m_clock.begin()) --it;
        return it->second + (sample - it->first) * 1'000'000 / kRate;
    }

    void show(const Piece& piece, const std::string& text, const std::string& tag) {
        // Antes de firmar o idioma, só mostra o que claramente é de algum: canto e barulho viram
        // pedaços de palavra de idioma nenhum.
        const bool sure = m_speech.sureOfLanguage() || !m_language.locked().empty();
        std::string spoken = m_speech.sureOfLanguage() ? baseLanguage(tag) : m_language.locked().empty() ? guessLanguage(text) : m_language.locked();
        if (spoken.empty() && (piece.final || m_speech.byPhrase()) && wordsIn(text) >= 4) spoken = baseLanguage(tag);
        const bool unknown = spoken.empty();
        if (unknown && (m_speech.tellsLanguage() || (!piece.final && wordsIn(text) < 4))) return;
        m_spoken = spoken;
        // Com o idioma só presumido, o original não aparece: se fosse engano, a frase trocaria no meio.
        const bool original = m_spoken == m_target && (sure || m_original == m_phrase || piece.final || wordsIn(text) >= 7);
        if (original) m_original = m_phrase;
        if (m_original != m_phrase) {
            if (m_spoken == m_target && !piece.final) return;
            // Para traduzir, frase mais longa: pedaço solto sai errado. A tradução é que vira páginas.
            m_splitter.setMaxColumns(m_spoken == "zh" || m_spoken == "ja" || m_spoken == "yue" ? 72 : 120);
            SourcePhrase s{m_source, m_phrase, piece.final, m_spoken, m_target, text, {}};
            for (const Unit& unit : piece.units) s.pts.push_back(heardAt(unit.start));
            m_translations.add(std::move(s));
            return;
        }
        m_splitter.setMaxColumns(kMaxCaptionColumns);
        PhraseUpdate u;
        u.source = m_source;
        u.phrase = m_phrase * kPagesPerPhrase;
        u.final = piece.final;
        u.language = m_spoken;
        u.target = m_target;
        u.text = text;
        uint32_t end = 0;
        for (const Unit& unit : piece.units) {
            u.stable = end;   // a última palavra ainda pode crescer
            end += uint32_t(unit.text.size()) + (unit.space && end ? 1 : 0);
            u.marks.push_back({end, heardAt(unit.start)});
        }
        if (piece.final) u.stable = end;
        send(pack(u));
    }

    Ear&                     m_speech;
    TranslationQueue&        m_translations;
    LanguageLock             m_language;
    PhraseSplitter           m_splitter{kMaxCaptionColumns};
    std::optional<Resampler> m_resampler;
    std::string              m_target = "pt", m_spoken;
    unsigned                 m_source = 0;
    uint64_t                 m_phrase = 1, m_original = 0;   // m_original: a última frase mostrada sem traduzir
    CaptureFilter            m_filter;
    std::vector<float>       m_audio, m_loose;    // 16 kHz, já tratado; m_loose, sem o limitador
    int64_t                  m_audioStart = 0;    // amostra absoluta de m_audio[0]
    int                      m_opened = 0;
    int64_t                  m_streamStart = 0;   // idem, do instante zero do fluxo aberto
    std::deque<std::pair<int64_t, int64_t>> m_clock;   // amostra absoluta, pts
};

// `models`: tamanho dos arquivos. `workMb`: o que mais é preciso. Devolve se tudo cabe na placa;
// senão, espera até `waitS` segundos por isso.
bool loadGpu(const std::wstring& dir, uint64_t models, uint64_t workMb, int waitS) {
    const HMODULE ggml = LoadLibraryW((dir + L"\\ggml.dll").c_str()), base = GetModuleHandleW(L"ggml-base.dll");
    const char* (*commit)();
    void (*quiet)(void (*)(int, const char*, void*), void*);
    void (*loadAll)(const char*);
    size_t (*count)();
    void* (*device)(size_t);
    int (*type)(void*);
    const char* (*describe)(void*);
    void (*memory)(void*, size_t*, size_t*);
    load(base, "ggml_commit", commit);
    load(base, "ggml_log_set", quiet);
    load(base, "ggml_backend_dev_type", type);
    load(base, "ggml_backend_dev_description", describe);
    load(base, "ggml_backend_dev_memory", memory);
    load(ggml, "ggml_backend_load_all_from_path", loadAll);
    load(ggml, "ggml_backend_dev_count", count);
    load(ggml, "ggml_backend_dev_get", device);
    // O módulo de fala veio com outro ggml; só funciona com este, e trocar um sozinho pode
    // corromper memória em vez de falhar.
    if (commit() != std::string("a08d6ab72")) throw Failure("subtitles.error.start", "versao do ggml");
    quiet([](int, const char*, void*) {}, nullptr);
    loadAll(reinterpret_cast<const char*>(std::filesystem::path(dir).u8string().c_str()));
    const uint64_t need = models + (workMb << 20);
    size_t best = 0, total = 0;
    bool gpu = false;
    const auto measure = [&] {
        best = 0;
        for (size_t i = 0; i < count(); ++i) {
            if (type(device(i)) == 0 || type(device(i)) > 2) continue;   // 1 = placa, 2 = placa integrada
            gpu = true;
            size_t mine = 0;
            memory(device(i), &mine, &total);
            const size_t budget = mine;
            const auto name = std::filesystem::path(reinterpret_cast<const char8_t*>(describe(device(i)))).wstring();
            const bool own = type(device(i)) == 1;   // a integrada usa a memória do PC
            if (own)
                if (const auto real = freeDedicated(name)) mine = std::min(mine, size_t(*real));
            if (mine >= best) { g_gpu = own ? name : L""; g_budget = budget; }
            best = std::max(best, mine);
        }
    };
    measure();
    if (!gpu) throw Failure("subtitles.error.gpu", "nenhuma placa com Vulkan");
    for (; waitS > 0 && best < need; --waitS) { Sleep(1000); measure(); }
    // Além dos modelos, uns 400 MB de trabalho e a sobra para o vídeo. Com os modelos padrão, dá 2800 MB.
    send(Packer(Msg::Mode).put(best < need).put("memoria da placa: " + std::to_string(best >> 20) + " MB livres, " + std::to_string(need >> 20) + " MB para caber tudo"));
    return best >= need;
}

// Um número que o app deixou no ambiente deste processo; 0 = nada.
int fromApp(const wchar_t* name) {
    wchar_t v[16];
    const DWORD n = GetEnvironmentVariableW(name, v, 16);
    return n && n < 16 ? _wtoi(v) : 0;
}

int run(wchar_t** arg) {
    const HANDLE in = HANDLE(_wcstoui64(arg[1], nullptr, 10));
    g_out = HANDLE(_wcstoui64(arg[2], nullptr, 10));
    Inbox inbox(in);

    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);   // a primeira preparação usa muita CPU
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    AddDllDirectory(arg[4]);
    AddDllDirectory(arg[3]);
    std::error_code ec;
    uint64_t models = 0;
    // O TinyASR não usa a placa: arg[5] é o programa dele, e arg[8], "tinyasr|idioma|threads|pasta dos pacotes".
    std::wstring tiny[3];
    if (wcsncmp(arg[8], L"tinyasr|", 8) == 0) {
        std::wstring rest = arg[8] + 8;
        for (const int i : {0, 1}) { const size_t bar = rest.find(L'|'); tiny[i] = rest.substr(0, bar); rest.erase(0, bar == std::wstring::npos ? bar : bar + 1); }
        tiny[2] = rest;
    }
    const bool onCpu = !tiny[2].empty();
    unsigned source = 0;   // o canal ouvido agora
    const auto openTiny = [&] {
        std::string language;
        for (const wchar_t c : tiny[0]) language += char(c);   // só ASCII
        return std::make_unique<TinySpeech>(arg[5], tiny[2], language, _wtoi(tiny[1].c_str()), [&](const std::string& heard, const std::string& missing) {
            send(Packer(Msg::Language).put(source).put(heard).put(missing));
        });
    };
    if (onCpu && arg[9] && arg[9] == std::wstring(L"fala")) {
        const auto ear = openTiny();
        send(Packer(Msg::Tested).put(tryTiny(*ear, std::filesystem::path(tiny[0]).string())));
        ExitProcess(0);
    }
    const auto bytesOf = [&](const wchar_t* path) {   // com todas as partes, se for dividido
        uint64_t all = 0;
        for (const auto& p : ModelFile::partsOf(path)) if (const auto size = std::filesystem::file_size(p, ec); !ec) all += size;
        return all;
    };
    for (const int i : {5, 6, 8}) if (!onCpu || i == 6) models += bytesOf(arg[i]);
    const bool onLlama = !onCpu && !ModelFile::read(arg[5]).speech();   // a arquitetura "asr" é do NeMo, que não usa mmproj
    const std::wstring companion = arg[8], trial = arg[9] ? arg[9] : L"";   // trial: "abre-fala" ou "abre", para um modelo da pessoa; "fala", ou o idioma em que o tradutor será testado
    // Com folga, tudo inteiro na placa. Sem ela, a placa e a RAM dividem os modelos: mais lento, mas roda.
    // `level`: 1 = a memória acabou com a legenda funcionando; 2 = nem dividindo abriu.
    const int level = fromApp(L"DFIPTV_LEGENDA_NIVEL");
    bool room = loadGpu(arg[4], models, onCpu ? 500 : onLlama ? 1000 : 806, fromApp(L"DFIPTV_LEGENDA_ESPERA"));   // medido além dos arquivos: 967 MB com o Qwen3-ASR; só a tradução, 105, mais a mesma folga
    room = room && !level;
    Server::fit = {level > 1 ? Place::Ram : room ? Place::Gpu : Place::Shared, marginMb, tellMode};
    g_served = bytesOf(arg[6]);
    if (onLlama) g_served = models;
    std::unique_ptr<Ear> ear;
    if (onCpu) ear = openTiny();
    else if (onLlama) ear = std::make_unique<ChunkSpeech>(arg[7], arg[5], companion);
    else {
        const std::filesystem::path model = arg[5];
        // A biblioteca abre o arquivo com nome em ANSI, que aqui é UTF-8 (res\legenda.manifest, desde o
        // Windows 10 1903). Antes disso, com o nome sem a pasta, ao menos acento na pasta não atrapalha.
        SetCurrentDirectoryW(model.parent_path().c_str());
        std::string file(size_t(WideCharToMultiByte(CP_ACP, 0, model.filename().c_str(), -1, nullptr, 0, nullptr, nullptr)), '\0');
        WideCharToMultiByte(CP_ACP, 0, model.filename().c_str(), -1, file.data(), int(file.size()), nullptr, nullptr);
        const auto openSpeech = [&](Place place) {
            tellMode("fala", place, false);
            auto speech = std::make_unique<Speech>(arg[3], file.c_str(), place == Place::Ram ? -1 : 0);
            if (speech->live()) {   // aquece antes de dizer que está pronta
                const std::vector<float> silence(Resampler::kRate / 25);
                Heard h;
                for (int i = 0; i < 75; ++i) { speech->push(silence.data(), silence.size()); while (speech->next(h)) {} }
                speech->close();
                ear = std::move(speech);
            } else ear = std::make_unique<NemoPieces>(std::move(speech));
            tellMode("fala", place, true);
        };
        Place place = Server::fit.first;
        if (level == 1)   // já faltou uma vez: só volta à placa se couber
            if (const auto free = freeNow(); free && *free < std::filesystem::file_size(model, ec) + (uint64_t(400) << 20)) place = Place::Ram;
        try {
            openSpeech(place);
        } catch (const Failure& e) {
            if (place == Place::Ram || std::string(e.what()).rfind("fala, codigo", 0) != 0) throw;
            ear.reset();
            openSpeech(Place::Ram);
        }
    }
    if (trial == L"fala" || trial == L"abre-fala") {
        const std::string result = trySpeech(*ear);
        send(Packer(Msg::Tested).put(trial == L"fala" ? result : std::string()));
        ExitProcess(0);
    }
    Translator translator(arg[7], arg[6]);
    if (trial == L"abre") {
        translator.translate("Good evening, and thank you for watching the news with us tonight.", "pt", "", [] { return false; });
        send(Packer(Msg::Tested).put(std::string()));
        ExitProcess(0);
    }
    if (!trial.empty()) {
        send(Packer(Msg::Tested).put(tryTranslation(translator, std::filesystem::path(trial).string())));
        ExitProcess(0);
    }
    for (const char* s : {"Good evening.", "The government announced a new plan for public transport this morning, and it starts next week."})
        translator.translate(s, "pt", "", [] { return false; });
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    send(Packer(Msg::Ready).put(kProtocol).put(ear->byPhrase()));

    TranslationQueue translations(translator);
    Listener listener(*ear, translations);
    std::deque<Message> queue;
    int64_t dropped = 0;
    auto alive = std::chrono::steady_clock::now();
    for (;;) {
        for (auto& m : inbox.take(std::chrono::milliseconds(!queue.empty() ? 0 : ear->async() ? 50 : 500))) queue.push_back(std::move(m));
        if (std::chrono::steady_clock::now() - alive > std::chrono::seconds(1)) {
            alive = std::chrono::steady_clock::now();
            send(Packer(Msg::Alive).put(uint64_t(dropped) + ear->lostMs()).put(translations.dropped()));
        }
        if (queue.empty()) {
            if (ear->async()) listener.poll();
            continue;
        }
        Message m = std::move(queue.front());
        queue.pop_front();
        if (m.type == Msg::Target) listener.setTarget(m.text());
        if (m.type == Msg::Sound) {
            const int volume = m.get<int>();
            const bool cut = m.get<bool>();
            if (m.ok) listener.setSound(volume, cut);
        }
        if (m.type != Msg::Audio) continue;
        AudioBlock b;
        b.source = m.get<unsigned>();
        b.pts = m.get<int64_t>();
        b.rate = m.get<int>();
        b.restart = m.get<bool>();
        b.mono = m.list<float>();
        if (!m.ok || b.rate < 8000 || b.rate > 384000 || b.mono.empty()) continue;
        // Depois de uma pausa da placa, o modelo alcança o presente em instantes (é umas dez vezes
        // mais rápido que a fala). Só pula o que ficou para trás se nem assim der conta.
        const int64_t blockMs = int64_t(b.mono.size()) * 1000 / b.rate;
        static bool skipped = false;
        const int64_t most = Server::fit.first == Place::Gpu ? 5000 : 12000;   // com um modelo na RAM, cada resposta demora
        if (int64_t(queue.size()) * blockMs > most || (skipped && int64_t(queue.size()) * blockMs > 300)) {
            skipped = true;
            dropped += blockMs;
            continue;
        }
        b.restart |= std::exchange(skipped, false);
        source = b.source;
        listener.hear(b);
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 9) return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    try {
        return run(argv);
    } catch (const Failure& e) {
        report(e);
    } catch (const std::exception&) {
        send(Packer(Msg::Fail).put(std::string("subtitles.error.start")).put(std::string("excecao")));
    }
    ExitProcess(1);
}
