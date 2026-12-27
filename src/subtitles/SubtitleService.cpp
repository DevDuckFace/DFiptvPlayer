#include "SubtitleService.h"

#include "LlamaUpdate.h"
#include "ModelFile.h"
#include "PackItems.h"
#include "Protocol.h"
#include "core/Log.h"
#include "core/Util.h"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

namespace dfiptv::subtitles {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE v) : h(v) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void reset() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); h = nullptr; }
};

// O processo auxiliar. Morre com este objeto, e com o app mesmo que o app caia: quem o mata é o
// Windows, ao fechar o Job.
class Helper {
public:
    // `trial`: abre só para um teste (Msg::Tested) e sai: "fala", ou o idioma em que testar a tradução.
    static std::unique_ptr<Helper> start(const Paths& p, const std::string& trial = {}) {
        auto me = std::make_unique<Helper>();
        Handle childIn, childOut, job(CreateJobObjectW(nullptr, nullptr));
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        if (!job.h || !CreatePipe(&childIn.h, &me->m_to.h, &inherit, 1 << 20) || !CreatePipe(&me->m_from.h, &childOut.h, &inherit, 1 << 16)) return nullptr;
        SetHandleInformation(me->m_to.h, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(me->m_from.h, HANDLE_FLAG_INHERIT, 0);

        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits, sizeof limits);

        // Só os dois canos passam para o processo, e nada mais do que o app tem aberto.
        HANDLE pass[] = {childIn.h, childOut.h};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<char> memory(size);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) return nullptr;
        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof pass, nullptr, nullptr);

        const std::wstring exe = util::widen(p.helperExe);
        std::wstring cmd = L"\"" + exe + L"\" " + std::to_wstring(uintptr_t(childIn.h)) + L" " + std::to_wstring(uintptr_t(childOut.h));
        for (const auto* s : {&p.speechDlls, &p.llamaDlls, &p.speechModel, &p.translateModel, &p.llamaServer}) cmd += L" \"" + util::widen(*s) + L"\"";
        if (!trial.empty()) cmd += L" " + util::widen(trial);
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                       std::filesystem::path(exe).parent_path().c_str(), &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!ok) return nullptr;
        Handle process(pi.hProcess), thread(pi.hThread);
        if (!AssignProcessToJobObject(job.h, process.h)) {
            TerminateProcess(process.h, 1);
            return nullptr;
        }
        ResumeThread(thread.h);
        std::swap(me->m_job.h, job.h);
        std::swap(me->m_process.h, process.h);
        return me;
    }
    ~Helper() { kill(); }

    // Pode ser chamado de outra thread, para soltar quem está preso em send() ou read().
    void kill() { if (m_job.h) TerminateJobObject(m_job.h, 1); }
    void waitExit() {   // o auxiliar e o servidor de tradução que ele abriu
        WaitForSingleObject(m_process.h, 5000);
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION job{};
        for (int i = 0; i < 250 && QueryInformationJobObject(m_job.h, JobObjectBasicAccountingInformation, &job, sizeof job, nullptr) && job.ActiveProcesses; ++i) Sleep(20);
    }
    bool send(Packer p) { return p.send(m_to.h); }
    bool read(Message& m) { return Message::read(m_from.h, m); }

private:
    Handle m_job, m_process, m_to, m_from;
};

class Service : public SubtitleService {
public:
    Service(Paths paths, AudioInput audio) : m_paths(std::move(paths)), m_audio(std::move(audio)) {
        packageChanged();
        loadChoices();
        m_worker = std::thread([this] { work(); });
        m_tasks = std::thread([this] { runTasks(); });
    }
    ~Service() override {
        {
            std::lock_guard lock(m_mutex);
            m_quit = true;
            m_enabled = false;
            m_cancel = true;
            if (m_helper) m_helper->kill();
            if (m_trial) m_trial->kill();
        }
        m_wake.notify_all();
        m_worker.join();
        m_tasks.join();
    }

    void setEnabled(bool on) override {
        if (on) packageChanged();
        {
            std::lock_guard lock(m_mutex);
            if (on == m_enabled) return;
            m_enabled = on;
            m_error.clear();
            m_crashes = 0;
            m_timeline.clear();
            if (on) {   // religar tenta de novo o que a pessoa escolheu
                for (auto& c : m_choices) if (c.fallback == "subtitles.model.failed") c.fallback.clear();
                m_llamaFailed = false;
            }
            if (!on && m_helper) {   // ele demora a sair: até lá, religar não é queda, e o que ele disser não vale
                m_helper->kill();
                m_stopped = true;
                m_ready = false;
            }
        }
        m_wake.notify_all();
    }
    bool enabled() const override { std::lock_guard lock(m_mutex); return m_enabled; }

    void setTargetLanguage(const std::string& code) override {
        std::lock_guard lock(m_mutex);
        if (code == m_target) return;
        m_target = code;
        m_targetSent = false;
        m_timeline.clear();
    }

    Status status() const override {
        std::lock_guard lock(m_mutex);
        if (!m_enabled) return {State::Off, ""};
        if (!m_installed) return {State::MissingPackage, ""};
        if (!m_audio.available()) return {State::Unavailable, ""};
        if (!m_error.empty()) return {State::Error, m_error};
        return {m_ready && !m_testing ? State::Listening : State::Preparing, ""};
    }

    Caption caption() const override {
        std::lock_guard lock(m_mutex);
        const unsigned source = m_audio.source();
        if (source != m_source) {
            m_source = source;
            m_timeline.clear();
        }
        Caption c;
        if (m_enabled && m_ready && source) c = m_timeline.at(m_audio.now());
        c.source = source;
        c.revision = m_last.revision;
        if (c.text != m_last.text || c.stableBytes != m_last.stableBytes || c.spokenLanguage != m_last.spokenLanguage || c.final != m_last.final
            || c.translated != m_last.translated || c.source != m_last.source || c.phrase != m_last.phrase) {
            ++c.revision;
            m_last = c;
        }
        return c;
    }
    Stats stats() const override {
        std::lock_guard lock(m_mutex);
        Stats s = m_stats;
        s.behind = m_ready && Clock::now() - m_skipped < 10s;
        return s;
    }

    bool installed() const override { return packageInstalled() && m_audio.available(); }
    bool packageInstalled() const override { std::lock_guard lock(m_mutex); return m_installed; }
    void packageChanged() override {
        bool ok = true;
        std::error_code ec;
        for (const auto* p : {&m_paths.helperExe, &m_paths.speechDlls, &m_paths.llamaDlls, &m_paths.speechModel, &m_paths.translateModel, &m_paths.llamaServer})
            ok &= !p->empty() && std::filesystem::exists(util::widen(*p), ec);
        ok = ok && std::filesystem::exists(util::widen(m_paths.llamaServer + "\\llama-server.exe"), ec);   // o pacote da 1.6.0 não o tinha
        { std::lock_guard lock(m_mutex); m_installed = ok; }
        m_wake.notify_all();
    }
    bool processRunning() const override { std::lock_guard lock(m_mutex); return m_helper || m_trial; }

    void chooseModel(ModelKind kind, const std::string& path) override {
        std::lock_guard lock(m_mutex);
        Choice& c = m_choices[int(kind)];
        if (m_task || m_quit) return;
        if (path.empty()) {
            const bool changes = !c.path.empty();
            c = {};
            if (changes) { saveChoices(); restart(); }
            return;
        }
        if (!m_installed) return;
        c.test = ModelStatus::Test::Testing;
        c.testing = path;
        c.reason.clear();
        begin([this, kind, path] { testModel(kind, path); });
    }
    ModelStatus model(ModelKind kind) const override {
        std::lock_guard lock(m_mutex);
        const Choice& c = m_choices[int(kind)];
        ModelStatus s;
        s.chosen = c.path;
        s.test = c.test;
        s.testing = c.testing;
        s.reasonKey = c.reason;
        s.fallbackKey = c.fallback;
        if (c.path.empty() || !c.fallback.empty()) {
            s.name = kind == ModelKind::Speech ? "Nemotron 3.5 ASR Streaming 0.6B" : "Hy-MT3 1.8B";
            s.bytes = defaultBytes(kind);
            return s;
        }
        s.name = c.file.name;
        s.bytes = c.file.bytes;
        if (kind == ModelKind::Translate)
            if (const auto w = c.file.languageWarning(m_target); !w.empty()) s.warningKeys.push_back(w);
        if (c.slow) s.warningKeys.push_back("subtitles.model.warn_slow");
        return s;
    }

    void findUpdate() override {
        std::lock_guard lock(m_mutex);
        if (m_task || m_quit || !m_installed || m_paths.dataDir.empty()) return;
        m_update = {};
        m_update.step = RuntimeStatus::Step::Checking;
        begin([this] {
            LlamaRelease found;
            const std::string bad = findLlama(m_paths.releasesUrl, m_cancel, found);
            std::lock_guard done(m_mutex);
            if (m_cancel) { m_update = {}; return; }
            if (!bad.empty()) { failUpdate(bad); return; }
            m_found = found;
            const bool newer = llamaNumber(found.version) > llamaNumber(currentLlama());
            m_update.step = newer ? RuntimeStatus::Step::Available : RuntimeStatus::Step::UpToDate;
            if (newer) { m_update.found = found.version; m_update.foundDate = found.date; m_update.foundBytes = found.bytes; }
        });
    }
    void downloadUpdate() override {
        std::lock_guard lock(m_mutex);
        if (m_task || m_quit || m_update.found.empty() || llamaNumber(m_found.version) <= llamaNumber(currentLlama())) return;
        m_update.step = RuntimeStatus::Step::Downloading;
        m_update.doneBytes = 0;
        m_update.reasonKey.clear();
        begin([this] { installUpdate(); });
    }
    void restoreOriginal() override {
        std::lock_guard lock(m_mutex);
        if (m_task || m_quit) return;
        m_update = {};
        m_llamaFailed = false;
        if (std::exchange(m_llama, {}).empty()) return;
        saveChoices();
        restart();
    }
    RuntimeStatus runtime() const override {
        std::lock_guard lock(m_mutex);
        RuntimeStatus s = m_update;
        s.original = originalLlama();
        s.current = currentLlama();
        return s;
    }

    bool busy() const override { std::lock_guard lock(m_mutex); return m_task != nullptr; }
    void cancelTask() override {
        std::lock_guard lock(m_mutex);
        if (!m_task) return;
        m_cancel = true;
        if (m_trial) m_trial->kill();
        m_wake.notify_all();
        // Quem desenha já vê o cancelamento; a tarefa termina sozinha em seguida.
        for (auto& c : m_choices) if (c.test == ModelStatus::Test::Testing) { c.test = ModelStatus::Test::None; c.testing.clear(); }
        if (m_update.step == RuntimeStatus::Step::Checking) m_update = {};
        else if (m_update.step == RuntimeStatus::Step::Downloading || m_update.step == RuntimeStatus::Step::Testing) {
            m_update.step = RuntimeStatus::Step::Available;
            m_update.doneBytes = 0;
        }
    }

private:
    bool wanted() const { return m_enabled && m_installed && m_error.empty() && !m_quit && !m_testing; }   // com m_mutex

    // Um modelo que a pessoa apontou. Vazio = o padrão.
    struct Choice {
        std::string        path;
        ModelFile          file;
        bool               slow = false;
        std::string        fallback;   // por que está valendo o padrão nesta vez
        ModelStatus::Test  test = ModelStatus::Test::None;
        std::string        testing, reason;
    };

    static uint64_t defaultBytes(ModelKind kind) {
        for (const auto& item : packItems()) if (item.id == (kind == ModelKind::Speech ? kAsrModelId : kTranslateId)) return item.size;
        return 0;
    }

    // --- as escolhas, em disco -------------------------------------------------------------
    std::filesystem::path llamaFolder() const { return std::filesystem::path(util::widen(m_paths.dataDir)) / L"llama"; }
    std::filesystem::path choicesFile() const { return std::filesystem::path(util::widen(m_paths.dataDir)) / L"legenda.json"; }
    void loadChoices() {
        if (m_paths.dataDir.empty()) return;
        std::ifstream in(choicesFile(), std::ios::binary);
        const auto j = nlohmann::json::parse(in, nullptr, false);
        if (!j.is_object()) return;
        const auto text = [](const nlohmann::json& o, const char* key) { const auto it = o.find(key); return it != o.end() && it->is_string() ? it->get<std::string>() : std::string(); };
        for (const int i : {0, 1}) {
            const auto it = j.find(i ? "speech" : "translate");
            if (it == j.end() || !it->is_object()) continue;
            m_choices[i].path = text(*it, "path");
            m_choices[i].file.name = util::narrow(std::filesystem::path(util::widen(m_choices[i].path)).stem().wstring());
            m_choices[i].slow = it->contains("slow") && (*it)["slow"].is_boolean() && (*it)["slow"].get<bool>();
        }
        m_llama = text(j, "llama");
        if (llamaNumber(m_llama) <= llamaNumber(originalLlama())) m_llama.clear();   // o app novo já trouxe uma igual ou mais nova
    }
    void saveChoices() {   // com m_mutex
        if (m_paths.dataDir.empty()) return;
        nlohmann::json j = nlohmann::json::object();
        for (const int i : {0, 1}) if (!m_choices[i].path.empty()) j[i ? "speech" : "translate"] = {{"path", m_choices[i].path}, {"slow", m_choices[i].slow}};
        if (!m_llama.empty()) j["llama"] = m_llama;
        const auto file = choicesFile();
        auto tmp = file;
        tmp += L".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
            if (!out.flush()) { LOG_W("Legenda: nao foi possivel guardar as escolhas"); return; }
        }
        if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) LOG_W("Legenda: nao foi possivel guardar as escolhas");
    }

    std::string originalLlama() const {   // "...\\llama-b13723-vulkan" -> "b13723"
        const std::string id = kLlamaRuntimeId;
        const size_t at = id.find('-') + 1;
        return id.substr(at, id.find('-', at) - at);
    }
    std::string currentLlama() const { return m_llama.empty() || m_llamaFailed ? originalLlama() : m_llama; }   // com m_mutex

    // O que abrir agora. Com m_mutex; o disco já foi conferido por checkChoices().
    Paths pathsNow() const {
        Paths p = m_paths;
        const Choice &t = m_choices[int(ModelKind::Translate)], &s = m_choices[int(ModelKind::Speech)];
        if (!t.path.empty() && t.fallback.empty()) p.translateModel = t.path;
        if (!s.path.empty() && s.fallback.empty()) p.speechModel = s.path;
        if (currentLlama() != originalLlama()) p.llamaServer = util::narrow((llamaFolder() / util::widen(m_llama)).wstring());
        return p;
    }
    // Os arquivos escolhidos ainda estão lá? Toca o disco, talvez um de rede: fora de m_mutex.
    void checkChoices() {
        std::string path[2], llama;
        { std::lock_guard lock(m_mutex); for (const int i : {0, 1}) path[i] = m_choices[i].path; llama = m_llama; }
        for (const int i : {0, 1}) {
            if (path[i].empty()) continue;
            auto file = ModelFile::read(util::widen(path[i]));
            const bool fits = file.unfit(ModelKind(i)).empty();
            std::lock_guard lock(m_mutex);
            Choice& c = m_choices[i];
            if (c.path != path[i]) continue;
            if (fits) { if (file.name.empty()) file.name = c.file.name; c.file = std::move(file); if (c.fallback == "subtitles.model.gone") c.fallback.clear(); }
            else c.fallback = file.bytes ? "subtitles.model.failed" : "subtitles.model.gone";
        }
        std::error_code ec;
        const bool here = llama.empty() || std::filesystem::exists(llamaFolder() / util::widen(llama) / L"llama-server.exe", ec);
        std::lock_guard lock(m_mutex);
        if (!here && m_llama == llama) m_llamaFailed = true;
    }
    // Não abriu com o que a pessoa escolheu: nesta vez, vale o padrão. false = o padrão não ajudaria. Com m_mutex.
    bool useDefaults(const std::string& key, const std::string& detail) {
        if (key == "subtitles.error.gpu") return false;   // sem placa, nada abre
        // Falta de memória não é defeito do que foi escolhido: só adianta trocar um modelo por outro menor.
        const bool memory = key == "subtitles.error.memory";
        const bool speech = detail.rfind("fala", 0) == 0, translation = detail.rfind("servidor", 0) == 0;
        bool any = false;
        for (const int i : {0, 1}) {
            Choice& c = m_choices[i];
            if (c.path.empty() || !c.fallback.empty() || (memory ? c.file.bytes <= defaultBytes(ModelKind(i)) : i ? translation : speech)) continue;
            c.fallback = "subtitles.model.failed";
            any = true;
        }
        if (!any && !memory && !speech && currentLlama() != originalLlama()) {
            m_llamaFailed = any = true;
            failUpdate("subtitles.update.test");
        }
        return any;
    }
    void failUpdate(const std::string& key) {   // com m_mutex
        m_update.step = RuntimeStatus::Step::Failed;
        m_update.reasonKey = key;
        LOG_W("Legenda: " + key);
    }
    // Reabre com o que vale agora. Com m_mutex.
    void restart() {
        m_error.clear();
        m_crashes = 0;
        if (m_helper) {
            m_helper->kill();
            m_stopped = true;
            m_ready = false;
            m_timeline.clear();
        }
        m_wake.notify_all();
    }

    // --- tarefas: testar um modelo, procurar e baixar o llama.cpp ---------------------------
    void begin(std::function<void()> task) {   // com m_mutex
        m_cancel = false;
        m_task = std::move(task);
        m_wake.notify_all();
    }
    void runTasks() {
        checkChoices();
        if (!m_paths.dataDir.empty()) {   // o que sobrou de uma versão já trocada
            std::string keep;
            { std::lock_guard lock(m_mutex); keep = m_llama; }
            removeOldLlama(llamaFolder(), keep);
        }
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait(lock, [&] { return m_quit || m_task; });
                if (m_quit) return;
                task = m_task;
            }
            task();
            { std::lock_guard lock(m_mutex); m_task = nullptr; m_testing = false; }
            m_wake.notify_all();
        }
    }

    // Abre tudo como na hora de usar, com `p`, e faz o teste curto. A legenda para enquanto isso:
    // os dois juntos não cabem na placa. "" ou aviso = passou; senão, uma chave de kModelReasons.
    std::string runTrial(const Paths& p, const std::string& what) {
        std::shared_ptr<Helper> helper;
        {
            std::unique_lock lock(m_mutex);
            m_testing = true;
            if (m_helper) { m_helper->kill(); m_stopped = true; m_ready = false; m_timeline.clear(); }
            m_wake.notify_all();
            m_wake.wait(lock, [&] { return !m_helper || m_quit; });
            if (m_cancel || m_quit) return {};
            helper = Helper::start(p, what);
            if (!helper) return "subtitles.model.unsupported";
            m_trial = helper;
        }
        std::atomic<bool> done = false;
        std::thread watchdog([&] {   // a primeira vez de cada versão prepara a placa e pode levar minutos
            std::unique_lock lock(m_mutex);
            if (!m_wake.wait_for(lock, 240s, [&] { return done || m_cancel || m_quit; })) helper->kill();
        });
        std::string result = "subtitles.model.no_answer", detail = "o processo parou";
        for (Message m; helper->read(m);) {
            if (m.type == Msg::Tested) { result = m.text(); detail.clear(); break; }
            if (m.type != Msg::Fail) continue;
            const std::string key = m.text();
            detail = m.text();
            result = key == "subtitles.error.memory" || key == "subtitles.error.gpu" ? "subtitles.model.memory" : key == "subtitles.error.crashed" ? "subtitles.model.no_answer" : "subtitles.model.unsupported";
            break;
        }
        { std::lock_guard lock(m_mutex); done = true; }
        m_wake.notify_all();
        watchdog.join();
        helper->kill();
        helper->waitExit();
        std::lock_guard lock(m_mutex);
        m_trial.reset();
        if (!result.empty() && !m_cancel) LOG_W("Legenda, teste: " + result + (detail.empty() ? "" : " (" + detail + ")"));
        return result;
    }
    static bool passed(const std::string& result) { return result.empty() || result == "subtitles.model.warn_slow"; }

    void testModel(ModelKind kind, const std::string& path) {
        auto file = ModelFile::read(util::widen(path));
        std::string result = file.unfit(kind);
        if (result.empty()) {
            checkChoices();
            Paths p;
            std::string what = "fala";
            {
                std::lock_guard lock(m_mutex);
                p = pathsNow();
                (kind == ModelKind::Speech ? p.speechModel : p.translateModel) = path;
                if (kind == ModelKind::Translate) what = m_target;
            }
            result = runTrial(p, what);
        }
        if (file.name.empty()) file.name = util::narrow(std::filesystem::path(util::widen(path)).stem().wstring());
        std::lock_guard lock(m_mutex);
        if (m_cancel || m_quit) return;
        Choice& c = m_choices[int(kind)];
        if (!passed(result)) {
            c.test = ModelStatus::Test::Rejected;
            c.reason = result;
            return;
        }
        c = {path, std::move(file), !result.empty(), {}, ModelStatus::Test::Accepted, path, {}};
        m_error.clear();
        saveChoices();
    }

    void installUpdate() {
        LlamaRelease r;
        { std::lock_guard lock(m_mutex); r = m_found; }
        { std::string keep; { std::lock_guard lock(m_mutex); keep = m_llama; } removeOldLlama(llamaFolder(), keep); }
        std::string bad = installLlama(r, llamaFolder(), m_cancel, [&](uint64_t done) {
            std::lock_guard lock(m_mutex);
            if (!m_cancel) m_update.doneBytes = std::min(done, r.bytes);
        });
        const auto dir = llamaFolder() / util::widen(r.version);
        if (bad.empty()) {
            checkChoices();
            Paths p;
            std::string target;
            {
                std::lock_guard lock(m_mutex);
                if (!m_cancel) m_update.step = RuntimeStatus::Step::Testing;
                p = pathsNow();
                target = m_target;
            }
            p.llamaServer = util::narrow(dir.wstring());
            const std::string result = m_cancel ? std::string() : runTrial(p, target);
            if (!passed(result)) bad = result == "subtitles.model.memory" ? "subtitles.update.memory" : "subtitles.update.test";
        }
        std::string keep;
        {
            std::lock_guard lock(m_mutex);
            if (m_cancel || m_quit) bad = "cancelado";
            else if (!bad.empty()) failUpdate(bad);
            else {
                m_llama = r.version;
                m_llamaFailed = false;
                m_update.step = RuntimeStatus::Step::Updated;
                m_error.clear();
                saveChoices();
            }
            keep = m_llama;
        }
        removeOldLlama(llamaFolder(), keep);   // a que não passou, ou a anterior
    }

    // A única thread que abre o processo e lê o áudio.
    void work() {
        for (;;) {
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait(lock, [&] { return m_quit || wanted(); });
                if (m_quit) return;
                if (!m_audio.available()) { m_wake.wait_for(lock, 1s, [&] { return m_quit || !wanted(); }); continue; }
            }
            session();
        }
    }

    void session() {
        checkChoices();
        Paths paths;
        { std::lock_guard lock(m_mutex); if (!wanted()) return; paths = pathsNow(); }
        std::shared_ptr<Helper> helper = Helper::start(paths);
        const auto began = Clock::now();
        {
            std::lock_guard lock(m_mutex);
            if (!helper) { fail("subtitles.error.start", "o processo nao abriu"); return; }
            m_failed = {};
            m_stats = {};
            m_droppedPhrases = 0;
            m_skipped = {};
            m_ready = false;
            m_targetSent = false;
            m_alive = began;
            m_phraseBase = m_phraseTop;   // os números do processo novo recomeçam; os da tela, não
            if (!wanted()) return;
            m_helper = helper;
            m_stopped = false;
        }
        bool gone = false;   // com m_mutex
        std::thread reader([&] {
            for (Message m; helper->read(m);) receive(m);
            std::lock_guard lock(m_mutex);
            gone = true;
        });

        std::vector<AudioBlock> blocks;
        for (;;) {
            blocks.clear();
            m_audio.read(blocks, 100ms);   // durante a preparação, só para não juntar som velho
            std::string target;
            bool ready;
            {
                std::lock_guard lock(m_mutex);
                if (gone || m_stopped || !wanted()) break;
                const auto quiet = Clock::now() - m_alive;
                if (quiet > (m_ready ? 20s : 240s)) { m_failed = {"subtitles.error.crashed", "sem resposta"}; break; }
                ready = m_ready;
                if (ready && !m_targetSent) { target = m_target; m_targetSent = true; }
            }
            if (!ready) continue;
            bool ok = target.empty() || helper->send(Packer(Msg::Target).put(target));
            for (const auto& b : blocks)
                ok = ok && helper->send(Packer(Msg::Audio).put(b.source).put(b.pts).put(b.rate).put(b.restart).put(b.mono));
            if (!ok) break;
        }
        helper->kill();
        reader.join();

        {
            std::lock_guard lock(m_mutex);
            if (wanted() && !m_stopped) {   // ninguém desligou: foi o processo que parou
                const bool was = std::exchange(m_ready, false);
                m_timeline.clear();
                // Uma queda isolada depois de funcionar: tenta mais uma vez, sem incomodar.
                if (m_failed.first.empty() && was && Clock::now() - began > 60s && !m_crashes++) LOG_W("Legenda: o processo parou; abrindo de novo");
                // Se a escolha é da pessoa, o padrão assume.
                else if (useDefaults(m_failed.first, m_failed.second)) LOG_W("Legenda: o escolhido nao abriu (" + m_failed.first + ", " + m_failed.second + "); usando o padrao");
                else if (m_failed.first == "subtitles.model.unsupported") fail("subtitles.error.memory", m_failed.second);
                else if (!m_failed.first.empty()) fail(m_failed.first, m_failed.second);
                else fail("subtitles.error.crashed", "o processo parou");
            }
            m_ready = false;
        }
        helper->waitExit();   // só então os arquivos do pacote e a memória da placa estão livres
        { std::lock_guard lock(m_mutex); m_helper.reset(); }
        m_wake.notify_all();   // um teste pode estar esperando a vez
    }

    void receive(Message& m) {
        std::lock_guard lock(m_mutex);
        if (m_stopped) return;
        m_alive = Clock::now();
        switch (m.type) {
        case Msg::Ready:
            if (m.get<uint32_t>() == kProtocol) m_ready = true;
            else m_failed = {"subtitles.error.start", "versao do auxiliar"};
            break;
        case Msg::Fail:
            m_failed.first = m.text();
            m_failed.second = m.text();
            break;
        case Msg::Alive: {
            const auto audio = m.get<uint64_t>();
            const auto phrases = m.get<uint64_t>();
            if (audio > m_stats.droppedMs || phrases > m_droppedPhrases) m_skipped = Clock::now();
            m_stats.droppedMs = audio;
            m_droppedPhrases = phrases;
            break;
        }
        case Msg::Phrase: {
            PhraseUpdate u = unpackPhrase(m);
            const unsigned source = m_audio.source();
            if (source != m_source) { m_source = source; m_timeline.clear(); }
            if (!m.ok || u.source != source || u.target != m_target || u.marks.empty()) break;   // do canal ou do idioma anterior
            const int late = int((m_audio.now() - u.marks.back().pts) / 1000);
            (u.translated ? m_stats.translateMs : m_stats.partialMs) = late;
            if (late > (u.final ? 5000 : 3000)) {   // a placa não deu conta: melhor pular para a fala atual
                m_skipped = Clock::now();
                break;
            }
            u.phrase += m_phraseBase;
            m_phraseTop = std::max(m_phraseTop, u.phrase);
            m_timeline.add(std::move(u));
            break;
        }
        default: break;
        }
    }

    void fail(const std::string& key, const std::string& detail) {   // com m_mutex
        m_error = key;
        LOG_W("Legenda: " + key + " (" + detail + ")");
    }

    const Paths      m_paths;
    const AudioInput m_audio;

    mutable std::mutex      m_mutex;
    std::condition_variable m_wake;
    bool                    m_stopped = false;   // o processo atual foi encerrado por setEnabled(false)
    bool                    m_quit = false, m_enabled = false, m_installed = false;
    std::string             m_target = "pt", m_error;
    std::shared_ptr<Helper> m_helper;
    bool                    m_ready = false, m_targetSent = false;
    int                     m_crashes = 0;
    Clock::time_point       m_alive;
    std::pair<std::string, std::string> m_failed;   // chave, detalhe técnico
    uint64_t                m_phraseBase = 0, m_phraseTop = 0;
    Stats                   m_stats;
    uint64_t                m_droppedPhrases = 0;
    Clock::time_point       m_skipped;   // a última vez que alguma fala ficou de fora
    mutable unsigned        m_source = 0;
    mutable Timeline        m_timeline;
    mutable Caption         m_last;

    Choice                  m_choices[2];        // por ModelKind
    std::string             m_llama;             // a versão baixada em uso; "" = a original
    bool                    m_llamaFailed = false;   // ela não abriu: nesta vez, vale a original
    RuntimeStatus           m_update;
    LlamaRelease            m_found;
    std::function<void()>   m_task;
    bool                    m_testing = false;   // um teste usa a placa: a legenda espera
    std::atomic<bool>       m_cancel = false;
    std::shared_ptr<Helper> m_trial;

    std::thread m_worker, m_tasks;
};

} // namespace

Paths installedPaths() {
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), DWORD(exe.size())));
    const auto dir = std::filesystem::path(exe).parent_path();
    Paths p;
    p.helperExe = util::narrow((dir / L"dfiptv-legenda.exe").wstring());
    p.speechDlls = util::narrow(itemDir(dir, kAsrRuntimeId).wstring());
    p.llamaDlls = p.llamaServer = util::narrow(itemDir(dir, kLlamaRuntimeId).wstring());
    p.dataDir = util::appDataDir();
    for (const auto& item : packItems()) {
        if (item.id == kAsrModelId) p.speechModel = util::narrow((itemDir(dir, item.id) / item.file).wstring());
        if (item.id == kTranslateId) p.translateModel = util::narrow((itemDir(dir, item.id) / item.file).wstring());
    }
    return p;
}

std::unique_ptr<SubtitleService> createSubtitleService(const Paths& paths, AudioInput audio) {
    return std::make_unique<Service>(paths, std::move(audio));
}

} // namespace dfiptv::subtitles
