#pragma once
// Fala com o TinyASR, no processador. Ele é GPL e fica num programa à parte (tinyasr/), com quem só
// se conversa por canos; o protocolo está em tinyasr/README.md. Aqui ficam a escolha do idioma do
// canal, o texto que só cresce (TinyText.h) e o que fazer quando ele atrasa.

#include "../TinyText.h"
#include "Speech.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace dfiptv::subtitles {

class TinySpeech : public Ear {
public:
    // `models`: a pasta dos pacotes; `language`: um código deles, ou "auto".
    // `told`: em "auto", o idioma ouvido e, se falta o pacote dele, ele de novo.
    TinySpeech(const std::filesystem::path& exe, const std::filesystem::path& models, std::string language, int threads,
               std::function<void(const std::string& detected, const std::string& missing)> told)
        : m_models(models), m_wanted(std::move(language)), m_told(std::move(told)) {
        start(exe, threads);
        std::unique_lock lock(m_mutex);
        if (!m_ready.wait_for(lock, std::chrono::seconds(30), [&] { return m_up || m_gone; }) || !m_up) throw Failure("subtitles.error.start", "fala, tinyasr: nao abriu");
    }
    TinySpeech(const TinySpeech&) = delete;   // vive até o fim do processo
    TinySpeech& operator=(const TinySpeech&) = delete;

    bool isOpen() const override { return m_open; }
    void open(const std::string&) override {   // o idioma é o escolhido, ou o que ele descobrir
        close();
        m_open = true;
        if (m_wanted != "auto") begin(m_wanted);
    }
    void close() override {
        if (m_stream) put(kClose, {});
        m_open = false;
        m_stream = 0;
        ++m_asked;   // resposta pendente do detector não vale mais
        m_waiting = false;
        m_pushed = m_done = m_askedAt = m_votedAt = 0;
        m_kept.clear();
        m_text.reset();
        m_language.reset();
    }
    void push(const float* samples, size_t count) override {
        if (m_stream) hear(samples, count);
        m_pushed += int64_t(count);
        if (m_wanted == "auto") {
            m_kept.insert(m_kept.end(), samples, samples + count);
            const size_t most = size_t(kRate) * 10;
            if (m_kept.size() > most + kRate) m_kept.erase(m_kept.begin(), m_kept.end() - ptrdiff_t(most));
            detect();
        }
        // Parou de vez, ou nunca alcança: melhor pular para a fala atual.
        if (m_stream && m_pushed - m_done > 12 * kRate) {
            m_lost += (m_pushed - m_done) * 1000 / kRate;
            begin(m_code);
        }
    }
    bool next(Heard& out) override {
        for (;;) {
            Frame f;
            {
                std::lock_guard lock(m_mutex);
                if (m_gone) throw Failure("subtitles.error.crashed", "fala, tinyasr: parou");
                if (m_frames.empty()) return false;
                f = std::move(m_frames.front());
                m_frames.pop_front();
            }
            const uint32_t id = f.number();
            if (f.type == kError) throw Failure("subtitles.error.start", "fala, tinyasr: " + f.text());
            if (f.type == kLanguage && id == m_asked && m_waiting) answered(f);
            if (f.type != kEvents || id != m_stream || !m_stream) continue;
            m_done = m_from + int64_t(f.number64());
            if (!m_text.add(eventsOf(f.text(), m_from * 1000 / kRate))) continue;
            out = {};
            out.units = m_text.units();
            out.text = textOf(out.units);
            out.nowMs = m_done * 1000 / kRate;
            out.language = m_code;
            out.final = m_text.final();
            return true;
        }
    }
    bool byPhrase() const override { return true; }
    bool sureOfLanguage() const override { return true; }
    bool async() const override { return true; }
    uint64_t lostMs() const override { return m_lost; }
    int64_t behindMs() const { return m_stream ? (m_pushed - m_done) * 1000 / kRate : 0; }

private:
    static constexpr int64_t kRate = 16000;
    enum : uint32_t { kOpen = 1, kAudio, kClose, kDetect, kReady = 100, kEvents, kLanguage, kError };
    struct Frame {
        uint32_t    type = 0;
        std::string data;
        size_t      at = 0;
        template <class T> T get() {
            T v{};
            if (data.size() - at >= sizeof v) { memcpy(&v, data.data() + at, sizeof v); at += sizeof v; }
            return v;
        }
        uint32_t number() { return get<uint32_t>(); }
        uint64_t number64() { return get<uint64_t>(); }
        std::string text() {
            const size_t n = std::min<size_t>(number(), data.size() - at);
            at += n;
            return data.substr(at - n, n);
        }
    };

    // A lista de eventos dele (tinyasr.h). `offsetMs`: o instante zero da sessão dele no nosso fluxo.
    static std::vector<TinyEvent> eventsOf(const std::string& json, int64_t offsetMs) {
        std::vector<TinyEvent> out;
        const auto all = nlohmann::json::parse(json, nullptr, false);
        for (const auto& e : all.is_array() ? all : nlohmann::json::array()) {
            const std::string type = e.is_object() ? e.value("type", "") : "";
            if (type != "commit" && type != "partial") continue;
            const auto list = e.find(type == "commit" ? "words" : "open");
            out.emplace_back();
            if (list == e.end() || !list->is_array()) continue;
            for (const auto& w : *list) {
                Unit u;
                if (w.is_object()) u.text = w.value("text", "");
                if (u.text.empty() || u.text[0] == '\n') continue;
                u.space = !w.value("join", false);
                u.start = offsetMs + int64_t(w.value("start", 0.) * 1000);
                u.end = std::max(u.start, offsetMs + int64_t(w.value("end", 0.) * 1000));
                (type == "commit" ? out.back().sure : out.back().open).push_back(std::move(u));
            }
        }
        return out;
    }

    // Ouve de novo a partir do som guardado, se houver, ou de agora em diante.
    void begin(const std::string& code) {
        m_code = code;
        const auto pack = m_models / (tinyPackOf(code) + ".tzf");
        const auto path = pack.u8string();
        // A primeira frase foi dita enquanto se descobria o idioma. Mais que 6 s ele demoraria a alcançar.
        const bool replay = !m_stream;
        const size_t keep = replay ? std::min(m_kept.size(), size_t(6 * kRate)) : 0;
        m_stream = ++m_streams;
        m_from = m_pushed - int64_t(keep);
        m_done = m_from;
        m_text.reset();
        std::string open;
        number(open, m_stream);
        text(open, code);
        text(open, std::string(reinterpret_cast<const char*>(path.data()), path.size()));
        put(kOpen, open);
        if (keep) hear(m_kept.data() + (m_kept.size() - keep), keep);
    }
    void hear(const float* samples, size_t count) { put(kAudio, {reinterpret_cast<const char*>(samples), count * sizeof(float)}); }

    // Enquanto não sabe, pergunta a cada segundo, sobre os últimos dez (o começo pode ser vinheta ou
    // outro idioma por baixo de uma tradução), e a cada cinco, só sobre eles. Depois, confere de vez
    // em quando se o canal mudou.
    void detect() {
        const bool known = !m_language.language().empty();
        if (m_waiting) return;
        m_vote = !known && m_pushed - m_votedAt >= 5 * kRate;
        const int64_t every = !known ? kRate : m_language.doubting() ? 4 * kRate : 8 * kRate;
        if (m_vote) m_votedAt = m_pushed;
        else if (m_pushed - m_askedAt < every) return;
        else m_askedAt = m_pushed;
        m_waiting = true;
        std::string ask;
        number(ask, ++m_asked);
        const size_t n = std::min(m_kept.size(), size_t(kRate) * (m_vote ? 5 : 10));
        ask.append(reinterpret_cast<const char*>(m_kept.data() + (m_kept.size() - n)), n * sizeof(float));
        put(kDetect, ask);
    }
    void answered(Frame& f) {
        m_waiting = false;
        const int speechMs = int(f.number());
        std::vector<TinyLanguage::Guess> top(std::min<uint32_t>(f.number(), 10));
        for (auto& g : top) { g.p = f.get<float>(); g.language = f.text(); }
        if (!(m_vote ? m_language.vote(speechMs, top) : m_language.add(speechMs, top))) return;
        // Pode ser um idioma que pacote nenhum entende: sem legenda também, e a tela diz qual é.
        std::string code = tinyCode(m_language.language());
        std::error_code ec;
        const bool here = !code.empty() && std::filesystem::exists(m_models / (tinyPackOf(code) + ".tzf"), ec);
        if (code.empty()) code = m_language.language();
        if (here) begin(code);
        else if (m_stream) { put(kClose, {}); m_stream = 0; m_text.reset(); }
        if (m_told) m_told(code, here ? "" : code);
    }

    static void number(std::string& to, uint32_t v) { to.append(reinterpret_cast<const char*>(&v), sizeof v); }
    static void text(std::string& to, const std::string& s) { number(to, uint32_t(s.size())); to += s; }
    void put(uint32_t type, const std::string& data) {
        std::string all;
        all.reserve(data.size() + 8);
        number(all, type);
        number(all, uint32_t(data.size()));
        all += data;
        for (size_t at = 0; at < all.size();) {
            DWORD n = 0;
            if (!WriteFile(m_to, all.data() + at, DWORD(all.size() - at), &n, nullptr) || !n) throw Failure("subtitles.error.crashed", "fala, tinyasr: parou");
            at += n;
        }
    }

    void start(const std::filesystem::path& exe, int threads) {
        HANDLE childIn = nullptr, childOut = nullptr, from = nullptr;
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        if (!CreatePipe(&childIn, &m_to, &inherit, 1 << 20) || !CreatePipe(&from, &childOut, &inherit, 1 << 16)) throw Failure("subtitles.error.start", "fala, tinyasr: cano");
        SetHandleInformation(m_to, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(from, HANDLE_FLAG_INHERIT, 0);
        // Fecha junto com este processo, seja como for que ele termine.
        m_job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

        HANDLE pass[] = {childIn, childOut};   // só estes dois passam para ele
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<char> memory(size);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = childIn;
        si.StartupInfo.hStdOutput = childOut;
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
        InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof pass, nullptr, nullptr);
        std::wstring cmd = L"\"" + exe.wstring() + L"\" \"" + (m_models / L"silero_vad.onnx").wstring() + L"\" \"" + (m_models / L"tinylid.bin").wstring() + L"\" " + std::to_wstring(threads);
        PROCESS_INFORMATION pi{};
        // Abaixo do normal: se o processador faltar, quem espera é a legenda, não o vídeo.
        const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS,
                                       nullptr, exe.parent_path().c_str(), &si.StartupInfo, &pi);
        const DWORD error = GetLastError();
        DeleteProcThreadAttributeList(si.lpAttributeList);
        CloseHandle(childIn);
        CloseHandle(childOut);
        if (!ok) throw Failure("subtitles.error.start", "fala, tinyasr: nao abriu, erro " + std::to_string(error));
        if (!AssignProcessToJobObject(m_job, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 1);
            throw Failure("subtitles.error.start", "fala, tinyasr: sem job");
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        std::thread([this, from] { listen(from); }).detach();
    }
    void listen(HANDLE from) {
        const auto readAll = [&](void* to, size_t size) {
            for (size_t at = 0; at < size;) {
                DWORD n = 0;
                if (!ReadFile(from, static_cast<char*>(to) + at, DWORD(size - at), &n, nullptr) || !n) return false;
                at += n;
            }
            return true;
        };
        for (;;) {
            uint32_t head[2]{};
            Frame f;
            bool ok = readAll(head, sizeof head) && head[1] <= (16u << 20);
            if (ok) { f.type = head[0]; f.data.resize(head[1]); ok = readAll(f.data.data(), f.data.size()); }
            {
                std::lock_guard lock(m_mutex);
                if (!ok) m_gone = true;
                else if (f.type == kReady) m_up = f.number() == 1;
                else m_frames.push_back(std::move(f));
            }
            m_ready.notify_all();
            if (!ok) return;
        }
    }

    const std::filesystem::path m_models;
    const std::string           m_wanted;
    const std::function<void(const std::string&, const std::string&)> m_told;
    HANDLE                      m_job = nullptr, m_to = nullptr;

    std::mutex              m_mutex;
    std::condition_variable m_ready;
    std::deque<Frame>       m_frames;
    bool                    m_up = false, m_gone = false;

    // Amostras, desde open().
    bool               m_open = false;
    int64_t            m_pushed = 0, m_done = 0;     // entregues; já ouvidas por ele
    int64_t            m_from = 0;                   // onde começa a sessão atual dele
    uint32_t           m_stream = 0, m_streams = 0;  // a sessão atual; 0 = nenhuma
    std::string        m_code;                       // idioma dela
    TinyText           m_text;
    std::vector<float> m_kept;                       // só em "auto"
    int64_t            m_askedAt = 0, m_votedAt = 0;
    uint32_t           m_asked = 0;
    bool               m_waiting = false, m_vote = false;
    TinyLanguage       m_language;
    uint64_t           m_lost = 0;
};

} // namespace dfiptv::subtitles
