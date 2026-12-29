#pragma once
// SubtitleService de mentira, só para testes e telas de demonstração: devolve frases de
// exemplo palavra por palavra, como o motor de verdade. Não entra no app.
// O texto depende só do relógio, que o teste pode trocar.

#include "subtitles/SubtitleService.h"
#include "subtitles/TinyText.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <vector>

namespace dfiptv::subtitles {

class FakeSubtitleService : public SubtitleService {
public:
    struct Options {
        bool        packageInstalled = true;
        std::string failWith;            // chave de erro: falha ao terminar de preparar
        AudioInput  audio;               // só `source` e `available` são usados; sem `source`, use setSource()
        int         prepareMs = 1500;
        int         firstWordMs = 700;   // da fala até o primeiro texto
        int         wordMs = 180;        // uma palavra nova a cada tanto
        int         holdMs = 2500;       // frase final na tela
        int         gapMs = 800;         // silêncio entre frases
        std::function<int64_t()> nowMs;  // vazio = relógio do sistema
        // Modelos: o nome do arquivo decide. "not_gguf.gguf" é recusado com subtitles.model.not_gguf,
        // "no_audio.gguf", com subtitles.model.no_audio; "gone.gguf" passa e some; qualquer outro passa.
        // "needs_companion.gguf" abre e pede o mmproj; "nemo.gguf" nunca usa um; "companion_wrong.gguf" está estragado, qualquer outro serve.
        // "with_companion.gguf" acha o mmproj sozinho.
        int         testMs = 2500;
        std::string updateFound = "b13729";   // "" = já está na mais nova
        std::string updateFailWith;           // chave subtitles.update.*: falha na etapa em que ela acontece
        int         checkMs = 800, downloadMs = 4000;
        // TinyASR: pacotes já baixados (com um deles, a base também está), e o que dá errado.
        std::vector<std::string> tinyInstalled;
        std::string tinyFailWith;             // chave subtitles.tiny.*
        int         tinyPackMs = 1500;        // cada pacote
        std::string tinyDetects = "en";       // "auto": o que o canal fala, tinyDetectMs depois de ligar ou trocar de canal
        int         tinyDetectMs = 3000;
        bool        tinyBroken = false;       // em uso, não abre: prepareMs depois de ligar, o padrão assume
    };

    FakeSubtitleService() : FakeSubtitleService(Options{}) {}
    explicit FakeSubtitleService(Options o) : m_o(std::move(o)), m_have(m_o.tinyInstalled.begin(), m_o.tinyInstalled.end()), m_tinyBase(!m_o.tinyInstalled.empty()) {}

    void setEnabled(bool on) override {
        std::lock_guard lock(m_mutex);
        if (on == m_enabled) return;
        m_enabled = on;
        m_enabledAt = now();
        restart();
    }
    bool enabled() const override { std::lock_guard lock(m_mutex); return m_enabled; }

    void setCaptureSound(const CaptureSound& sound) override {
        std::lock_guard lock(m_mutex);
        m_sound = sound;
        m_sound.volume = std::clamp(sound.volume, kCaptureVolumeMin, kCaptureVolumeMax);
    }
    CaptureSound captureSound() const override { std::lock_guard lock(m_mutex); return m_sound; }

    void setTargetLanguage(const std::string& code) override {
        std::lock_guard lock(m_mutex);
        if (code == m_target || !samples().count(code)) return;
        m_target = code;
        restart();
    }

    // Troca de canal, quando não há Options::audio.source. 0 = nenhum.
    void setSource(unsigned source) { std::lock_guard lock(m_mutex); m_source = source; }

    Status status() const override {
        std::lock_guard lock(m_mutex);
        const State s = stateNow();
        return {s, s == State::Error ? m_o.failWith : ""};
    }

    Caption caption() const override {
        std::lock_guard lock(m_mutex);
        const unsigned source = m_o.audio.source ? m_o.audio.source() : m_source;
        if (source != m_heard) {
            m_heard = source;
            restart();
        }
        Caption c;
        c.source = source;
        c.revision = m_base;
        if (!source || stateNow() != State::Listening || tinyMissing()) return c;

        int64_t t = now() - std::max(m_startedAt, m_enabledAt + m_o.prepareMs);
        const auto& list = samples().at(m_target);
        for (size_t i = 0;; ++i) {
            const Sample& s = list[i % list.size()];
            const auto ends = wordEnds(s.text);
            const int64_t last = m_o.firstWordMs + int64_t(ends.size() - 1) * m_o.wordMs;
            if (t < last + m_o.holdMs) {
                if (t < m_o.firstWordMs) { c.revision = m_base + i * 1000; return c; }
                const size_t n = std::min<size_t>(size_t((t - m_o.firstWordMs) / std::max(1, m_o.wordMs)), ends.size() - 1);
                c.text = s.text.substr(0, ends[n]);
                c.stableBytes = n + 1 == ends.size() ? c.text.size() : n ? ends[n - 1] : 0;
                c.spokenLanguage = s.spoken;
                c.final = n + 1 == ends.size();
                c.translated = m_target != s.spoken;
                c.phrase = m_base + i + 1;
                c.revision = m_base + i * 1000 + n + 1;
                return c;
            }
            t -= last + m_o.holdMs + m_o.gapMs;
            if (t < 0) { c.revision = m_base + (i + 1) * 1000; return c; }
        }
    }
    Stats stats() const override { return {m_o.firstWordMs, m_o.firstWordMs, 0}; }

    bool installed() const override { std::lock_guard lock(m_mutex); return m_o.packageInstalled && canHear(); }
    bool packageInstalled() const override { std::lock_guard lock(m_mutex); return m_o.packageInstalled; }
    void packageChanged() override {}
    void setPackageInstalled(bool installed) {
        std::lock_guard lock(m_mutex);
        m_o.packageInstalled = installed;
        m_enabledAt = now();
        restart();
    }
    bool processRunning() const override {
        std::lock_guard lock(m_mutex);
        const State s = stateNow();
        return s == State::Preparing || s == State::Listening;
    }

    void chooseModel(ModelKind kind, const std::string& path) override {
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task != Task::None) return;
        ModelStatus& m = m_models[int(kind)];
        m.companionHint.clear();
        m_companion.clear();
        if (path.empty()) { m = defaultModel(kind); if (kind == ModelKind::Speech) m_tiny.inUse = false; return; }
        if (stemOf(path) == "with_companion") m_companion = path.substr(0, path.size() - stemOf(path).size() - 5) + "mmproj-with_companion.gguf";
        m.test = ModelStatus::Test::Testing;
        m.testing = path;
        m.reasonKey.clear();
        start(kind == ModelKind::Speech ? Task::Speech : Task::Translate);
    }
    void chooseCompanion(ModelKind kind, const std::string& path) override {
        std::lock_guard lock(m_mutex);
        advance();
        ModelStatus& m = m_models[int(kind)];
        if (m_task != Task::None || path.empty() || (m.test != ModelStatus::Test::NeedsCompanion && !m.takesCompanion)) return;
        if (m.test != ModelStatus::Test::NeedsCompanion) m.testing = m.chosen;
        if (stemOf(path) == "companion_wrong") { m.test = ModelStatus::Test::NeedsCompanion; m.reasonKey = "subtitles.model.companion_wrong"; return; }
        m_companion = path;
        m.test = ModelStatus::Test::Testing;
        m.reasonKey.clear();
        m.companionHint.clear();
        start(kind == ModelKind::Speech ? Task::Speech : Task::Translate);
    }
    ModelStatus model(ModelKind kind) const override { std::lock_guard lock(m_mutex); advance(); return m_models[int(kind)]; }

    void findUpdate() override {
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task != Task::None) return;
        m_runtime = {RuntimeStatus::Step::Checking, m_runtime.current, m_runtime.original};
        start(Task::Update);
    }
    void downloadUpdate() override {
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task != Task::None || m_runtime.step != RuntimeStatus::Step::Available) return;
        m_runtime.step = RuntimeStatus::Step::Downloading;
        start(Task::Update);
    }
    void restoreOriginal() override {
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task == Task::None) m_runtime = {RuntimeStatus::Step::Idle, m_runtime.original, m_runtime.original};
    }
    RuntimeStatus runtime() const override {
        std::lock_guard lock(m_mutex);
        advance();
        RuntimeStatus r = m_runtime;
        r.speechToo = m_models[1].takesCompanion && m_models[1].fallbackKey.empty();
        return r;
    }

    TinyStatus tiny() const override {
        std::lock_guard lock(m_mutex);
        advance();
        TinyStatus s = m_tiny;
        s.active = s.inUse && !tinyDown();
        if (s.inUse && !s.active) { s.step = TinyStatus::Step::Failed; s.reasonKey = "subtitles.tiny.failed"; }
        if (!m_tinyBase) s.baseBytes = kBase;
        s.allBytes = kBase;
        s.missingBytes = s.baseBytes;
        if (m_tinyBase) s.installedBytes = kBase * 2;
        for (const auto& f : tinyPacks()) {
            const bool here = m_have.count(f.id) > 0;
            s.packs.push_back({f.id, f.languages, f.bytes, here});
            s.allBytes += f.bytes;
            (here ? s.installedBytes : s.missingBytes) += here ? f.bytes * 6 / 5 : f.bytes;
        }
        if (tinyHeard()) { s.detected = m_o.tinyDetects; if (tinyMissing()) s.missing = s.detected; }
        return s;
    }
    void useTiny(const std::string& wanted) override {
        const std::string language = wanted == "auto" ? wanted : tinyCode(wanted);
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task != Task::None || !m_tinyBase || (language != "auto" && !m_have.count(packOf(language)))) return;
        m_tiny.inUse = true;
        m_tiny.language = language;
        m_tiny.step = TinyStatus::Step::Idle;
        m_enabledAt = now();
        restart();
    }
    void downloadTiny(const std::string& language) override {
        std::lock_guard lock(m_mutex);
        const std::string id = packOf(tinyCode(language));
        if (language == "auto" || !id.empty()) fetch(id.empty() || m_have.count(id) ? std::vector<std::string>{} : std::vector<std::string>{id});
    }
    void downloadAllTiny() override {
        std::lock_guard lock(m_mutex);
        std::vector<std::string> ids;
        for (const auto& f : tinyPacks()) if (!m_have.count(f.id)) ids.push_back(f.id);
        fetch(ids);
    }
    void removeTiny(const std::string& packId) override {
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task != Task::None) return;
        if (packId.empty()) { m_have.clear(); m_tinyBase = false; m_tiny = {}; restart(); }
        else if (!m_tiny.inUse || packId != packOf(m_tiny.language)) m_have.erase(packId);
    }

    bool busy() const override { std::lock_guard lock(m_mutex); advance(); return m_task != Task::None; }
    void cancelTask() override {
        std::lock_guard lock(m_mutex);
        advance();
        if (m_task == Task::Tiny) m_tiny.step = TinyStatus::Step::Idle;
        else if (m_task == Task::Update) {
            const bool found = m_runtime.step != RuntimeStatus::Step::Checking;
            m_runtime.step = found ? RuntimeStatus::Step::Available : RuntimeStatus::Step::Idle;
            m_runtime.doneBytes = 0;
        } else if (m_task != Task::None) {
            ModelStatus& m = m_models[m_task == Task::Speech];
            m.test = ModelStatus::Test::None;
            m.testing.clear();
        }
        m_task = Task::None;
        for (ModelStatus& m : m_models)
            if (m.test == ModelStatus::Test::NeedsCompanion) { m.test = ModelStatus::Test::None; m.testing.clear(); m.reasonKey.clear(); m.companionHint.clear(); }
    }

private:
    static std::string stemOf(const std::string& path) {
        const size_t slash = path.find_last_of("/\\");
        const std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
        return name.substr(0, name.rfind('.'));
    }

    enum class Task { None, Translate, Speech, Update, Tiny };

    static constexpr uint64_t kBase = 6'500'000;
    static std::string packOf(const std::string& language) {
        for (const auto& f : tinyPacks()) for (const auto& l : f.languages) if (l == language) return f.id;
        return {};
    }
    // Com m_mutex.
    bool tinyDown() const { return m_o.tinyBroken && m_enabled && m_tiny.inUse && now() - m_enabledAt >= m_o.prepareMs; }
    // Em "auto", o canal já foi reconhecido?
    bool tinyHeard() const { return m_enabled && !tinyDown() && m_tiny.inUse && m_tiny.language == "auto" && now() - std::max(m_startedAt, m_enabledAt + m_o.prepareMs) >= m_o.tinyDetectMs; }
    bool tinyMissing() const { return tinyHeard() && !m_have.count(packOf(m_o.tinyDetects)); }
    void fetch(std::vector<std::string> ids) {
        advance();
        if (m_task != Task::None || (ids.empty() && m_tinyBase)) return;
        m_queue = std::move(ids);
        m_tiny.step = TinyStatus::Step::Downloading;
        m_tiny.reasonKey.clear();
        m_tiny.doneBytes = 0;
        m_tiny.donePacks = 0;
        m_tiny.totalPacks = int(m_queue.size());
        m_tiny.totalBytes = m_tinyBase ? 0 : kBase;
        for (const auto& f : tinyPacks()) if (std::count(m_queue.begin(), m_queue.end(), f.id)) m_tiny.totalBytes += f.bytes;
        start(Task::Tiny);
    }
    void advanceTiny(int64_t t) const {
        using Step = TinyStatus::Step;
        const auto fail = [&] { m_tiny.step = Step::Failed; m_tiny.reasonKey = m_o.tinyFailWith; m_task = Task::None; };
        if (m_tiny.step == Step::Downloading) {
            const int64_t whole = std::max<int64_t>(1, int64_t(std::max<size_t>(1, m_queue.size())) * m_o.tinyPackMs);
            m_tiny.doneBytes = uint64_t(double(m_tiny.totalBytes) * double(std::min(t, whole)) / double(whole));
            const int done = int(std::min<int64_t>(t / std::max(1, m_o.tinyPackMs), int64_t(m_queue.size())));
            if (t > 0 && m_o.tinyFailWith == "subtitles.tiny.not_published" && !m_tinyBase) return fail();
            if (t * 2 > whole && !m_o.tinyFailWith.empty() && m_o.tinyFailWith != "subtitles.tiny.failed") return fail();
            for (; m_tiny.donePacks < done; ++m_tiny.donePacks) { m_tinyBase = true; m_have.insert(m_queue[size_t(m_tiny.donePacks)]); }
            if (t < whole) return;
            m_tinyBase = true;
            m_tiny.step = Step::Testing;
            start(Task::Tiny);
        } else if (t >= m_o.testMs) {
            if (!m_o.tinyFailWith.empty()) return fail();
            m_tiny.step = Step::Idle;
            m_task = Task::None;
        }
    }

    static ModelStatus defaultModel(ModelKind kind) {
        ModelStatus m;
        m.name = kind == ModelKind::Speech ? "nemotron-3.5-asr-streaming-0.6b" : "Hy MT3 1.8B";
        m.bytes = kind == ModelKind::Speech ? 742090464 : 1348432160;
        return m;
    }
    void start(Task task) const { m_task = task; m_taskAt = now(); }

    // Com m_mutex: leva a tarefa até onde o relógio já chegou.
    void advance() const {
        using Step = RuntimeStatus::Step;
        using Test = ModelStatus::Test;
        if (m_task == Task::None) return;
        const int64_t t = now() - m_taskAt;
        if (m_task == Task::Tiny) return advanceTiny(t);
        if (m_task == Task::Update) {
            RuntimeStatus& r = m_runtime;
            const auto fail = [&] { r.step = Step::Failed; r.reasonKey = m_o.updateFailWith; m_task = Task::None; };
            const std::string& bad = m_o.updateFailWith;
            if (r.step == Step::Checking && t >= m_o.checkMs) {
                m_task = Task::None;
                if (bad == "subtitles.update.offline" || bad == "subtitles.update.none") return fail();
                r.step = m_o.updateFound.empty() || m_o.updateFound == r.current ? Step::UpToDate : Step::Available;
                if (r.step == Step::Available) { r.found = m_o.updateFound; r.foundDate = "2026-12-27"; r.foundBytes = 31196067; }
            } else if (r.step == Step::Downloading) {
                r.doneBytes = uint64_t(double(r.foundBytes) * double(std::min<int64_t>(t, m_o.downloadMs)) / std::max(1, m_o.downloadMs));
                if (t < m_o.downloadMs) return;
                if (bad == "subtitles.update.corrupt" || bad == "subtitles.update.disk") return fail();
                r.step = Step::Testing;
                start(Task::Update);
            } else if (r.step == Step::Testing && t >= m_o.testMs) {
                if (!bad.empty()) return fail();
                m_task = Task::None;
                r.step = Step::Updated;
                r.current = r.found;
            }
            return;
        }
        if (t < m_o.testMs) return;
        const ModelKind kind = m_task == Task::Speech ? ModelKind::Speech : ModelKind::Translate;
        ModelStatus& m = m_models[int(kind)];
        m_task = Task::None;
        const std::string stem = stemOf(m.testing);
        const std::string key = "subtitles.model." + stem;
        const auto among = [&](const auto& keys) { return std::find(std::begin(keys), std::end(keys), key) != std::end(keys); };
        if (among(kModelReasons)) { m.test = Test::Rejected; m.reasonKey = key; return; }
        if (stem == "needs_companion" && m_companion.empty()) { m.test = Test::NeedsCompanion; m.companionHint = "mmproj-needs_companion.gguf"; return; }
        m.test = Test::Accepted;
        if (kind == ModelKind::Speech) m_tiny.inUse = false;
        m.chosen = m.testing;
        m.companion = m_companion;
        m.takesCompanion = kind == ModelKind::Speech && stem != "nemo" && (!among(kModelFallbacks) || stem == "companion_gone");
        m.name = stem;
        m.bytes = 573126848;
        m.fallbackKey.clear();
        if (among(kModelFallbacks)) { m.fallbackKey = key; m.name = defaultModel(kind).name; m.bytes = defaultModel(kind).bytes; }
    }

    struct Sample { std::string text, spoken; };

    // A segunda frase de cada idioma é "falada" nele mesmo (sem tradução); a terceira ocupa
    // perto do limite de duas linhas.
    static const std::map<std::string, std::vector<Sample>>& samples() {
        static const std::map<std::string, std::vector<Sample>> all = {
            {"pt", {{"Boa noite, começa agora o jornal.", "en"}, {"Vamos ao vivo para a capital.", "pt"},
                    {"A previsão para amanhã é de chuva forte em toda a região, com ventos do litoral.", "en"}}},
            {"en", {{"Good evening, the news starts now.", "pt"}, {"We are going live to the capital.", "en"},
                    {"Heavy rain is expected across the whole region tomorrow, with winds from the coast.", "pt"}}},
            {"es", {{"Buenas noches, empieza el noticiero.", "en"}, {"Vamos en directo a la capital.", "es"},
                    {"Mañana se esperan lluvias fuertes en toda la región, con vientos desde la costa.", "en"}}},
            {"fr", {{"Bonsoir, le journal commence.", "en"}, {"Nous partons en direct de la capitale.", "fr"},
                    {"De fortes pluies sont attendues demain dans la région, avec du vent sur la côte.", "en"}}},
            {"de", {{"Guten Abend, die Nachrichten beginnen.", "en"}, {"Wir schalten live in die Hauptstadt.", "de"},
                    {"Morgen wird in der ganzen Region starker Regen erwartet, dazu Wind an der Küste.", "en"}}},
            {"it", {{"Buonasera, inizia il telegiornale.", "en"}, {"Andiamo in diretta nella capitale.", "it"},
                    {"Domani sono previste forti piogge in tutta la regione, con vento lungo la costa.", "en"}}},
            {"tr", {{"İyi akşamlar, haberler başlıyor.", "en"}, {"Canlı yayınla başkente gidiyoruz.", "tr"},
                    {"Yarın tüm bölgede şiddetli yağmur ve kıyı kesimlerinde kuvvetli rüzgâr bekleniyor.", "en"}}},
            {"ru", {{"Добрый вечер, начинаем новости.", "en"}, {"Прямое включение из столицы.", "ru"},
                    {"Завтра во всём регионе ожидается сильный дождь, а на побережье сильный ветер.", "en"}}},
            {"zh", {{"晚上好，新闻现在开始。", "en"}, {"我们现在直播连线首都。", "zh"},
                    {"预计明天整个地区将有大雨，沿海地区还会出现大风，请大家出门时注意安全。", "en"}}},
        };
        return all;
    }

    // Onde cada palavra termina; sem espaços (chinês), a cada dois caracteres.
    static std::vector<size_t> wordEnds(const std::string& s) {
        std::vector<size_t> ends;
        const bool spaces = s.find(' ') != std::string::npos;
        int chars = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            if (spaces) {
                if (s[i] == ' ') ends.push_back(i);
            } else if ((s[i] & 0xC0) != 0x80 && i && ++chars % 2 == 0) {
                ends.push_back(i);
            }
        }
        ends.push_back(s.size());
        return ends;
    }

    int64_t now() const {
        if (m_o.nowMs) return m_o.nowMs();
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    State stateNow() const {
        if (!m_enabled) return State::Off;
        if (!m_o.packageInstalled) return State::MissingPackage;
        if (!canHear()) return State::Unavailable;
        advance();
        if (m_task != Task::None && m_task != Task::Tiny && (m_task != Task::Update || m_runtime.step == RuntimeStatus::Step::Testing)) {
            m_enabledAt = now();   // o teste usa a placa: depois dele, prepara de novo
            return State::Preparing;
        }
        if (now() - m_enabledAt < m_o.prepareMs) return State::Preparing;
        return m_o.failWith.empty() ? State::Listening : State::Error;
    }
    bool canHear() const { return !m_o.audio.available || m_o.audio.available(); }
    void restart() const {   // com m_mutex: volta à primeira frase, com números que nunca se repetem
        m_startedAt = now();
        m_base += 1'000'000'000;
    }

    mutable std::mutex m_mutex;
    Options            m_o;
    bool               m_enabled = false;
    std::string        m_target = "pt";
    CaptureSound       m_sound;
    unsigned           m_source = 0;
    mutable unsigned   m_heard = 0;
    mutable int64_t    m_enabledAt = 0;
    mutable ModelStatus   m_models[2] = {defaultModel(ModelKind::Translate), defaultModel(ModelKind::Speech)};
    mutable RuntimeStatus m_runtime{RuntimeStatus::Step::Idle, "b13723", "b13723"};
    mutable Task          m_task = Task::None;
    std::string           m_companion;   // do modelo em teste
    mutable std::set<std::string>    m_have;      // pacotes do TinyASR
    mutable bool                     m_tinyBase = false;
    mutable TinyStatus               m_tiny;
    std::vector<std::string>         m_queue;
    mutable int64_t       m_taskAt = 0;
    mutable int64_t    m_startedAt = 0;
    mutable uint64_t   m_base = 0;
};

} // namespace dfiptv::subtitles
