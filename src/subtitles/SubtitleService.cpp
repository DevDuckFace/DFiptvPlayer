#include "SubtitleService.h"

#include "LlamaUpdate.h"
#include "ModelFile.h"
#include "PackItems.h"
#include "Protocol.h"
#include "TinyInstall.h"
#include "TinyText.h"
#include "core/Log.h"
#include "core/Util.h"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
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
struct Files : Paths {
    std::string companion;   // o mmproj do modelo de fala; "" = nenhum. Se ele é do NeMo ou do llama.cpp, o auxiliar vê no arquivo
    int         level = 0;   // 0 = na placa, se couber; 1 = a placa e a RAM dividem os modelos; 2 = só na RAM
    int         waitS = 0;   // quanto esperar para caber na placa, antes de dividir
    // Fala com o TinyASR: `speechModel` é o programa dele, e `companion`, como abri-lo.
    void useTiny(const std::filesystem::path& folder, const std::string& language, int threads) {
        speechModel = util::narrow((folder / L"1" / L"dfiptv-tinyasr.exe").wstring());
        companion = "tinyasr|" + language + "|" + std::to_string(threads) + "|" + util::narrow((folder / L"modelos").wstring());
    }
    bool tiny() const { return companion.rfind("tinyasr|", 0) == 0; }
};

class Helper {
public:
    // `trial`: abre só para um teste (Msg::Tested) e sai: "fala", ou o idioma em que testar a tradução.
    static std::unique_ptr<Helper> start(const Files& p, const std::string& trial = {}) {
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
        for (const auto* s : {&p.speechDlls, &p.llamaDlls, &p.speechModel, &p.translateModel, &p.llamaServer, &p.companion}) cmd += L" \"" + util::widen(*s) + L"\"";
        if (!trial.empty()) cmd += L" " + util::widen(trial);
        // GGML_VK_...: se faltar memória na placa, o Vulkan usa a RAM. O llama-server herda daqui.
        const std::pair<std::wstring, int> mine[] = {{L"GGML_VK_ALLOW_SYSMEM_FALLBACK=", 1}, {L"DFIPTV_LEGENDA_NIVEL=", p.level}, {L"DFIPTV_LEGENDA_ESPERA=", p.waitS}};
        std::wstring env;
        wchar_t* all = GetEnvironmentStringsW();
        for (const wchar_t* e = all; e && *e; e += wcslen(e) + 1)
            if (std::none_of(std::begin(mine), std::end(mine), [&](const auto& m) { return _wcsnicmp(e, m.first.c_str(), m.first.size()) == 0; })) env.append(e, wcslen(e) + 1);
        if (all) FreeEnvironmentStringsW(all);
        for (const auto& [name, value] : mine) env += name + std::to_wstring(value) + L'\0';
        env += L'\0';
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, env.data(),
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
        loadTinyFiles();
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
        if (m_soundSave) saveChoices();
    }

    void setEnabled(bool on) override {
        if (on) packageChanged();
        {
            std::lock_guard lock(m_mutex);
            if (on == m_enabled) return;
            m_enabled = on;
            m_error.clear();
            m_crashes = m_level = 0;
            m_timeline.clear();
            m_tinyFailed = false;   // já ao desligar: quem olha active antes de religar não troca os vídeos de lugar à toa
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

    void setCaptureSound(const CaptureSound& wanted) override {
        CaptureSound sound = wanted;
        sound.volume = std::clamp(sound.volume, kCaptureVolumeMin, kCaptureVolumeMax);
        {
            std::lock_guard lock(m_mutex);
            if (sound == m_sound) return;
            m_sound = sound;
            m_soundSent = false;
            m_soundSave = Clock::now() + 700ms;   // só depois que a barra parar
        }
        m_wake.notify_all();
    }
    CaptureSound captureSound() const override { std::lock_guard lock(m_mutex); return m_sound; }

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
        s.behind = m_ready && !m_shared && Clock::now() - m_skipped < 10s;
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
        c.hint.clear();
        if (path.empty()) {
            const bool changes = !c.path.empty() || (kind == ModelKind::Speech && m_tiny.inUse);
            if (kind == ModelKind::Speech) m_tiny.inUse = false;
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
    void chooseCompanion(ModelKind kind, const std::string& path) override {
        std::lock_guard lock(m_mutex);
        Choice& c = m_choices[int(kind)];
        const bool asked = c.test == ModelStatus::Test::NeedsCompanion;
        if (m_task || m_quit || path.empty() || (!asked && !takesCompanion())) return;
        if (!asked) c.testing = c.path;
        c.test = ModelStatus::Test::Testing;
        c.reason.clear();
        begin([this, kind, model = c.testing, path] { testModel(kind, model, path); });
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
        s.companionHint = c.hint;
        s.takesCompanion = kind == ModelKind::Speech && takesCompanion();
        if (c.path.empty() || !c.fallback.empty()) {
            s.name = kind == ModelKind::Speech ? "Nemotron 3.5 ASR Streaming 0.6B" : "Hy-MT3 1.8B";
            s.bytes = defaultBytes(kind);
            return s;
        }
        s.name = c.file.name;
        s.bytes = c.file.bytes;
        s.companion = c.companion;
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
        s.speechToo = speechOnLlama();
        return s;
    }

    TinyStatus tiny() const override {
        std::lock_guard lock(m_mutex);
        TinyStatus s = m_tiny;
        s.active = s.inUse && !m_tinyFailed;
        for (const auto& f : m_tinyFiles) {
            const bool pack = !f.languages.empty(), here = m_tinyHere.count(f.id) > 0;
            if (pack) s.packs.push_back({f.id, f.languages, f.bytes, here});
            s.allBytes += f.bytes;
            if (here) continue;
            s.missingBytes += f.bytes;
            if (!pack) s.baseBytes += f.bytes;
        }
        if (s.inUse && s.language == "auto" && m_ready && m_heard.source && m_heard.source == m_audio.source()) {
            s.detected = m_heard.language;
            if (!m_heard.missing.empty() && !m_tinyHere.count(tinyPackOf(m_heard.missing))) s.missing = m_heard.missing;
        }
        return s;
    }
    void useTiny(const std::string& wanted) override {
        const std::string language = wanted == "auto" ? wanted : tinyCode(wanted);
        std::lock_guard lock(m_mutex);
        if (m_task || m_quit || !tinyBaseHere() || (language != "auto" && !m_tinyHere.count(tinyPackOf(language)))) return;
        m_tiny.inUse = true;
        m_tiny.language = language;
        m_tiny.step = TinyStatus::Step::Idle;
        m_tiny.reasonKey.clear();
        m_tinyFailed = false;
        m_choices[int(ModelKind::Speech)] = {};
        saveChoices();
        restart();
    }
    void downloadTiny(const std::string& wanted) override {
        const std::string language = wanted == "auto" ? wanted : tinyCode(wanted);
        std::lock_guard lock(m_mutex);
        const std::string id = language == "auto" ? "" : tinyPackOf(language);
        if (language == "auto" || !id.empty()) fetchTinyFiles([&](const TinyFile& f) { return f.id == id; }, language);
    }
    void downloadAllTiny() override {
        std::lock_guard lock(m_mutex);
        fetchTinyFiles([](const TinyFile&) { return true; }, m_tiny.language);
    }
    void removeTiny(const std::string& packId) override {
        std::lock_guard lock(m_mutex);
        if (m_task || m_quit || m_paths.dataDir.empty()) return;
        if (!packId.empty() && (!tinyKnown(packId) || (m_tiny.inUse && packId == tinyPackOf(m_tiny.language)))) return;
        if (packId.empty() && m_tiny.inUse) { m_tiny.inUse = false; m_tiny.language = "auto"; saveChoices(); }
        m_tiny.step = TinyStatus::Step::Idle;
        begin([this, packId] {
            std::error_code ec;
            {   // um arquivo aberto não pode ser apagado
                std::unique_lock lock(m_mutex);
                if (m_helper) {
                    m_testing = true;
                    m_helper->kill();
                    m_stopped = true;
                    m_ready = false;
                    m_timeline.clear();
                }
                m_wake.notify_all();
                m_wake.wait(lock, [&] { return !m_helper || m_quit; });
            }
            if (packId.empty()) std::filesystem::remove_all(tinyFolder(), ec);
            else for (const auto& p : {tinyFile(packId), tinyPart(packId)}) std::filesystem::remove(p, ec);
            scanTiny();
        });
    }

    bool busy() const override { std::lock_guard lock(m_mutex); return m_task != nullptr; }
    void cancelTask() override {
        std::lock_guard lock(m_mutex);
        if (!m_task)
            for (auto& c : m_choices) if (c.test == ModelStatus::Test::NeedsCompanion) { c.test = ModelStatus::Test::None; c.testing.clear(); c.reason.clear(); c.hint.clear(); }
        if (!m_task) return;
        m_cancel = true;
        if (m_trial) m_trial->kill();
        m_wake.notify_all();
        // Quem desenha já vê o cancelamento; a tarefa termina sozinha em seguida.
        for (auto& c : m_choices) if (c.test == ModelStatus::Test::Testing) { c.test = ModelStatus::Test::None; c.testing.clear(); }
        if (m_tiny.step == TinyStatus::Step::Downloading || m_tiny.step == TinyStatus::Step::Testing) m_tiny.step = TinyStatus::Step::Idle;
        if (m_update.step == RuntimeStatus::Step::Checking) m_update = {};
        else if (m_update.step == RuntimeStatus::Step::Downloading || m_update.step == RuntimeStatus::Step::Testing) {
            m_update.step = RuntimeStatus::Step::Available;
            m_update.doneBytes = 0;
        }
    }

private:
    bool wanted() const { return m_enabled && m_installed && m_error.empty() && !m_quit && !m_testing; }   // com m_mutex

    // O modelo de fala escolhido roda no llama.cpp, e está valendo. Com m_mutex.
    bool speechOnLlama() const { const Choice& c = m_choices[int(ModelKind::Speech)]; return !c.path.empty() && c.fallback.empty() && c.file.onLlama(); }
    bool takesCompanion() const { return speechOnLlama() || (!m_choices[1].path.empty() && m_choices[1].fallback == "subtitles.model.companion_gone"); }

    // Um modelo que a pessoa apontou. Vazio = o padrão.
    struct Choice {
        std::string        path, companion;   // companion: o mmproj, se usa um
        ModelFile          file;               // `bytes` já com o mmproj
        std::string        fallback;   // por que está valendo o padrão nesta vez
        ModelStatus::Test  test = ModelStatus::Test::None;
        std::string        testing, reason, hint;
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
            m_choices[i].companion = text(*it, "mmproj");
            m_choices[i].file.name = util::narrow(std::filesystem::path(util::widen(m_choices[i].path)).stem().wstring());
        }
        if (const auto it = j.find("tiny"); it != j.end() && it->is_object()) {
            const std::string language = text(*it, "language");
            m_tiny.language = tinyPackOf(language).empty() ? "auto" : language;
            m_tiny.inUse = it->contains("inUse") && (*it)["inUse"].is_boolean() && (*it)["inUse"].get<bool>();
        }
        if (const auto it = j.find("sound"); it != j.end() && it->is_object()) {
            const auto volume = it->find("volume"), cut = it->find("cutBackground");
            if (volume != it->end() && volume->is_number()) m_sound.volume = int(std::clamp(volume->get<double>(), double(kCaptureVolumeMin), double(kCaptureVolumeMax)));
            if (cut != it->end() && cut->is_boolean()) m_sound.cutBackground = cut->get<bool>();
        }
        m_llama = text(j, "llama");
        if (llamaNumber(m_llama) <= llamaNumber(originalLlama())) m_llama.clear();   // o app novo já trouxe uma igual ou mais nova
    }
    void saveChoices() {   // com m_mutex
        m_soundSave.reset();
        if (m_paths.dataDir.empty()) return;
        nlohmann::json j = nlohmann::json::object();
        for (const int i : {0, 1}) if (!m_choices[i].path.empty()) j[i ? "speech" : "translate"] = {{"path", m_choices[i].path}};
        if (!m_choices[1].path.empty() && !m_choices[1].companion.empty()) j["speech"]["mmproj"] = m_choices[1].companion;
        if (m_tiny.inUse || m_tiny.language != "auto") j["tiny"] = {{"inUse", m_tiny.inUse}, {"language", m_tiny.language}};
        if (m_sound != CaptureSound{}) j["sound"] = {{"volume", m_sound.volume}, {"cutBackground", m_sound.cutBackground}};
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

    // --- TinyASR ---------------------------------------------------------------------------
    // Com 2, a legenda chega mais cedo; num processador pequeno, fariam falta aos vídeos.
    const int kTinyThreads = std::thread::hardware_concurrency() < 4 ? 1 : 2;
    std::filesystem::path tinyFolder() const { return std::filesystem::path(util::widen(m_paths.dataDir)) / L"tinyasr"; }
    std::filesystem::path tinyFile(const std::string& id) const {
        if (id == kTinyZip) return tinyFolder() / L"1" / L"dfiptv-tinyasr.exe";
        const bool pack = tinyKnown(id) && !tinyKnown(id)->languages.empty();
        return tinyFolder() / L"modelos" / util::widen(pack ? id + ".tzf" : id);
    }
    std::filesystem::path tinyPart(const std::string& id) const { return tinyFolder() / (id == kTinyZip ? util::widen(id) : L"modelos\\" + util::widen(id) + L".part"); }
    const TinyFile* tinyKnown(const std::string& id) const {
        for (const auto& f : m_tinyFiles) if (f.id == id) return &f;
        return nullptr;
    }
    bool tinyBaseHere() const {   // com m_mutex
        for (const auto& f : m_tinyFiles) if (f.languages.empty() && !m_tinyHere.count(f.id)) return false;
        return true;
    }
    void loadTinyFiles() {   // na ordem em que são baixados: o programa pode nem estar publicado
        m_tinyFiles.push_back({kTinyZip, {}, kTinyZipBytes, kTinyZipSha256});
        for (const auto* list : {&tinyBase(), &tinyPacks()}) m_tinyFiles.insert(m_tinyFiles.end(), list->begin(), list->end());
        if (m_paths.tinyTable.empty()) return;
        const auto j = nlohmann::json::parse(m_paths.tinyTable, nullptr, false);
        for (auto& f : m_tinyFiles) if (j.is_object() && j.contains(f.id)) { f.bytes = j[f.id][0].get<uint64_t>(); f.sha256 = j[f.id][1].get<std::string>(); }
    }
    // O que está no disco. Fora de m_mutex.
    void scanTiny() {
        if (m_paths.dataDir.empty()) return;
        std::set<std::string> here;
        uint64_t bytes = 0;
        for (const auto& f : m_tinyFiles) {
            std::error_code ec;
            const auto size = std::filesystem::file_size(tinyFile(f.id), ec);
            if (!ec) { here.insert(f.id); bytes += size; }
        }
        std::lock_guard lock(m_mutex);
        m_tinyHere = std::move(here);
        m_tiny.installedBytes = bytes;
        if (m_tiny.inUse && (!tinyBaseHere() || (m_tiny.language != "auto" && !m_tinyHere.count(tinyPackOf(m_tiny.language))))) failTiny("subtitles.tiny.failed");
    }
    // Nesta vez, a fala volta ao modelo padrão. Com m_mutex.
    void failTiny(const std::string& key) {
        if (key == "subtitles.tiny.failed" && m_tiny.inUse) m_tinyFailed = true;
        m_tiny.step = TinyStatus::Step::Failed;
        m_tiny.reasonKey = key;
        LOG_W("Legenda: " + key);
    }
    void fetchTinyFiles(const std::function<bool(const TinyFile&)>& wanted, const std::string& language) {   // com m_mutex
        if (m_task || m_quit || !m_installed || m_paths.dataDir.empty()) return;
        std::vector<TinyFile> files;
        for (const auto& f : m_tinyFiles) if (!m_tinyHere.count(f.id) && (f.languages.empty() || wanted(f))) files.push_back(f);
        if (files.empty()) return;
        m_tiny.step = TinyStatus::Step::Downloading;
        m_tiny.reasonKey.clear();
        m_tiny.doneBytes = m_tiny.totalBytes = 0;
        m_tiny.donePacks = m_tiny.totalPacks = 0;
        for (const auto& f : files) { m_tiny.totalBytes += f.bytes; m_tiny.totalPacks += !f.languages.empty(); }
        begin([this, files, language] { installTiny(files, language); });
    }
    std::string installTinyFile(const TinyFile& f, const std::function<void(uint64_t)>& progress) {
        std::error_code ec;
        const auto part = tinyPart(f.id);
        if (f.id != kTinyZip) {
            const std::string base = m_paths.tinyModelsUrl.empty() ? kTinyModels : m_paths.tinyModelsUrl;
            const std::string bad = fetchTiny(base + f.id + (f.languages.empty() ? ".gz" : ".tzf.gz"), part, f.bytes, f.sha256, m_cancel, progress);
            return bad.empty() ? installTinyModel(part, tinyFile(f.id)) : bad;
        }
        if (!f.bytes) return "subtitles.tiny.not_published";
        std::filesystem::create_directories(tinyFolder(), ec);
        const auto copy = std::filesystem::path(util::widen(m_paths.tinyDir)) / util::widen(kTinyZip);
        if (!m_paths.tinyDir.empty() && sha256Of(copy) == f.sha256 && std::filesystem::copy_file(copy, part, std::filesystem::copy_options::overwrite_existing, ec))
            return installTinyProgram(part, tinyFolder());
        std::string url, bad = findTinyZip(m_paths.tinyReleasesUrl, m_cancel, url);
        if (bad.empty()) bad = fetchTiny(url, part, f.bytes, f.sha256, m_cancel, progress);
        return bad.empty() ? installTinyProgram(part, tinyFolder()) : bad;
    }
    void installTiny(const std::vector<TinyFile>& files, std::string language) {
        std::error_code ec;
        std::filesystem::create_directories(tinyFolder() / L"modelos", ec);
        std::string bad;
        uint64_t before = 0, total = 0;
        for (const auto& f : files) total += f.bytes;
        // Descompactados eles crescem até um terço, e o Windows precisa de alguma folga.
        if (const auto space = std::filesystem::space(tinyFolder(), ec); ec || space.available < total + total / 2 + (300u << 20)) bad = "subtitles.tiny.disk";
        for (const auto& f : files) {
            if (!bad.empty() || m_cancel) break;
            bad = installTinyFile(f, [&](uint64_t done) {
                std::lock_guard lock(m_mutex);
                if (!m_cancel) m_tiny.doneBytes = before + done;
            });
            before += f.bytes;
            scanTiny();   // cada pacote pronto já vale
            std::lock_guard lock(m_mutex);
            if (bad.empty() && !m_cancel) { m_tiny.doneBytes = before; m_tiny.donePacks += !f.languages.empty(); }
        }
        if (bad.empty() && !m_cancel) {
            Files p{m_paths, {}};
            {
                std::lock_guard lock(m_mutex);
                m_tiny.step = TinyStatus::Step::Testing;
                if (!m_tinyHere.count(tinyPackOf(language))) language = "auto";
                p.useTiny(tinyFolder(), language, tinyThreads());
            }
            if (!runTrial(p, "fala", true).empty()) bad = "subtitles.tiny.failed";
        }
        std::lock_guard lock(m_mutex);
        if (m_cancel || m_quit) return;
        if (!bad.empty()) {
            const bool was = m_tinyFailed;
            failTiny(bad);
            m_tinyFailed = was;   // o que já estava em uso continua
            return;
        }
        m_tiny.step = TinyStatus::Step::Idle;
        // O canal esperava por este pacote.
        if (m_tiny.inUse && (m_tinyFailed || (!m_heard.missing.empty() && m_tinyHere.count(tinyPackOf(m_heard.missing))))) {
            m_tinyFailed = false;
            m_heard = {};
            restart();
        }
    }
    int tinyThreads() const { return m_paths.tinyThreads ? m_paths.tinyThreads : kTinyThreads; }

    // O que abrir agora. Com m_mutex; o disco já foi conferido por checkChoices().
    Files pathsNow() const {
        Files p{m_paths, {}};
        const Choice &t = m_choices[int(ModelKind::Translate)], &s = m_choices[int(ModelKind::Speech)];
        if (!t.path.empty() && t.fallback.empty()) p.translateModel = t.path;
        if (!s.path.empty() && s.fallback.empty()) { p.speechModel = s.path; p.companion = s.companion; }
        if (m_tiny.inUse && !m_tinyFailed) p.useTiny(tinyFolder(), m_tiny.language, tinyThreads());
        p.level = m_level;
        if (m_tinyFailed) p.waitS = 30;   // com o TinyASR, os vídeos usam a placa; ele falhou, e a tela leva alguns segundos para tirá-los de lá
        if (currentLlama() != originalLlama()) p.llamaServer = util::narrow((llamaFolder() / util::widen(m_llama)).wstring());
        return p;
    }
    // Os arquivos escolhidos ainda estão lá? Toca o disco, talvez um de rede: fora de m_mutex.
    void checkChoices() {
        std::string path[2], companion, llama;
        { std::lock_guard lock(m_mutex); for (const int i : {0, 1}) path[i] = m_choices[i].path; companion = m_choices[1].companion; llama = m_llama; }
        for (const int i : {0, 1}) {
            if (path[i].empty()) continue;
            auto file = ModelFile::read(util::widen(path[i]));
            const bool fits = file.unfit().empty();
            bool heard = true;   // o mmproj ainda está lá
            if (i && fits && file.onLlama() && !companion.empty()) {
                const auto mmproj = ModelFile::read(util::widen(companion));
                heard = !*mmproj.problem;
                file.bytes += mmproj.bytes;
            }
            std::lock_guard lock(m_mutex);
            Choice& c = m_choices[i];
            if (c.path != path[i] || (i && c.companion != companion)) continue;
            if (fits && !heard) c.fallback = "subtitles.model.companion_gone";
            else if (fits) { if (file.name.empty()) file.name = c.file.name; c.file = std::move(file); if (c.fallback == "subtitles.model.gone" || c.fallback == "subtitles.model.companion_gone") c.fallback.clear(); }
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
        // Nem na RAM coube. Não é defeito do que foi escolhido: só adianta trocar um modelo por outro menor.
        const bool memory = key == "subtitles.error.memory";
        const bool speech = detail.rfind("fala", 0) == 0, translation = detail.rfind("servidor", 0) == 0;
        bool any = false;
        if (speech && m_tiny.inUse && !m_tinyFailed) {
            failTiny("subtitles.tiny.failed");
            any = true;
        }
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
        if (any) m_level = 0;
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
        m_crashes = m_level = 0;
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
        scanTiny();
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
                while (!m_quit && !m_task) {
                    const auto save = m_soundSave;   // cópia: outra thread pode mudá-lo durante a espera
                    if (!save) m_wake.wait(lock);
                    else if (Clock::now() >= *save) saveChoices();
                    else m_wake.wait_until(lock, *save);
                }
                if (m_quit) return;
                task = m_task;
            }
            task();
            { std::lock_guard lock(m_mutex); m_task = nullptr; m_testing = false; }
            m_wake.notify_all();
        }
    }

    // Abre tudo como na hora de usar, com `p`, e faz o teste curto. A legenda para enquanto isso:
    // os dois juntos não cabem na placa. "" = passou; senão, uma chave de kModelReasons.
    // `alongside`: este teste não usa a placa, e a legenda continua.
    std::string runTrial(Files p, const std::string& what, bool alongside = false) {
        for (;; ++p.level) {   // faltar memória na placa não reprova: tenta de novo, com mais na RAM
            bool memory = false;
            const std::string result = runTrialOnce(p, what, alongside, memory);
            if (!memory || p.level >= 2) return result;
        }
    }
    std::string runTrialOnce(const Files& p, const std::string& what, bool alongside, bool& memory) {
        std::shared_ptr<Helper> helper;
        {
            std::unique_lock lock(m_mutex);
            m_testing = !alongside;
            if (m_helper && !alongside) { m_helper->kill(); m_stopped = true; m_ready = false; m_timeline.clear(); }
            m_wake.notify_all();
            m_wake.wait(lock, [&] { return !m_helper || alongside || m_quit; });
            if (m_cancel || m_quit) return {};
            helper = Helper::start(p, what);
            if (!helper) return "subtitles.model.unsupported";
            m_trial = helper;
        }
        std::atomic<bool> done = false, slow = false;
        std::thread watchdog([&] {   // a primeira vez de cada versão prepara a placa e pode levar minutos
            std::unique_lock lock(m_mutex);
            const auto began = Clock::now();
            while (!m_wake.wait_for(lock, 1s, [&] { return done || m_cancel || m_quit; }))
                if (Clock::now() - began > (slow ? 900s : 240s)) { helper->kill(); break; }
        });
        std::string result = "subtitles.model.unsupported", detail = "o processo parou";
        for (Message m; helper->read(m);) {
            if (m.type == Msg::Tested) { result = m.text(); detail.clear(); break; }
            if (m.type == Msg::Mode) { slow = m.get<bool>() || slow; LOG_I("Legenda, teste: " + m.text()); continue; }
            if (m.type != Msg::Fail) continue;
            const std::string key = m.text();
            detail = m.text();
            memory = key == "subtitles.error.memory";
            result = key == "subtitles.model.no_audio" ? key : "subtitles.model.unsupported";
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

    // Fica à espera de um mmproj; o que estava em uso continua.
    void askCompanion(const std::filesystem::path& model, const std::string& reason) {
        std::lock_guard lock(m_mutex);
        if (m_cancel || m_quit) return;
        Choice& c = m_choices[int(ModelKind::Speech)];
        c.test = ModelStatus::Test::NeedsCompanion;
        c.reason = reason;
        c.hint = "mmproj-" + util::narrow(model.filename().wstring());
    }

    // `companion`: o mmproj que a pessoa apontou; "" = procurar na pasta do modelo. Sem nenhum, ele
    // abre assim mesmo: há os que ouvem sozinhos.
    void testModel(ModelKind kind, const std::string& path, std::string companion = {}) {
        const std::filesystem::path where = util::widen(path);
        auto file = ModelFile::read(where);
        std::string result = file.unfit();
        if (kind == ModelKind::Translate || !file.onLlama()) companion.clear();
        else if (result.empty()) {
            // O que a pessoa apontou não é comparado com o modelo: quem diz se combinam é o llama.cpp.
            if (!companion.empty() && *ModelFile::read(util::widen(companion)).problem) return askCompanion(where, "subtitles.model.companion_wrong");
            if (companion.empty()) companion = util::narrow(file.findCompanion(where).wstring());
            std::error_code ec;
            if (!companion.empty()) file.bytes += std::filesystem::file_size(util::widen(companion), ec);
        }
        if (result.empty()) {
            checkChoices();
            Files p;
            const std::string what = kind == ModelKind::Speech ? "abre-fala" : "abre";   // só abrir e responder sem erro
            {
                std::lock_guard lock(m_mutex);
                p = pathsNow();
                (kind == ModelKind::Speech ? p.speechModel : p.translateModel) = path;
                if (kind == ModelKind::Speech) p.companion = companion;
            }
            result = runTrial(p, what);
            // Abriu, mas não ouve sozinho: não é recusa, só falta o mmproj.
            if (result == "subtitles.model.no_audio" && companion.empty()) return askCompanion(where, {});
        }
        if (file.name.empty()) file.name = util::narrow(std::filesystem::path(util::widen(path)).stem().wstring());
        std::lock_guard lock(m_mutex);
        if (m_cancel || m_quit) return;
        Choice& c = m_choices[int(kind)];
        if (!result.empty()) {
            c.test = ModelStatus::Test::Rejected;
            c.reason = result;
            c.hint.clear();
            return;
        }
        c = {path, companion, std::move(file), {}, ModelStatus::Test::Accepted, path, {}, {}};
        if (kind == ModelKind::Speech) m_tiny.inUse = false;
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
            Files p;
            std::string target;
            bool hears = false;
            {
                std::lock_guard lock(m_mutex);
                hears = speechOnLlama();
                if (!m_cancel) m_update.step = RuntimeStatus::Step::Testing;
                p = pathsNow();
                // Um modelo da pessoa só precisa abrir: se ele responde mal, a culpa não é da versão nova.
                const Choice& own = m_choices[int(ModelKind::Translate)];
                target = !own.path.empty() && own.fallback.empty() ? "abre" : m_target;
            }
            p.llamaServer = util::narrow(dir.wstring());
            std::string result = m_cancel ? std::string() : runTrial(p, target);
            if (result.empty() && hears && !p.tiny() && !m_cancel) result = runTrial(p, "abre-fala");   // ela também vai ouvir, com o modelo da pessoa
            if (!result.empty()) bad = "subtitles.update.test";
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
        Files paths;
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
            m_targetSent = m_soundSent = false;
            m_alive = began;
            m_phraseBase = m_phraseTop;   // os números do processo novo recomeçam; os da tela, não
            if (!wanted()) return;
            m_helper = helper;
            m_stopped = false;
            m_byPhrase = paths.tiny();
            m_shared = false;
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
            std::optional<CaptureSound> sound;
            bool ready;
            {
                std::lock_guard lock(m_mutex);
                if (gone || m_stopped || !wanted()) break;
                const auto quiet = Clock::now() - m_alive;
                if (quiet > (m_shared ? (m_ready ? 200s : 900s) : (m_ready ? 20s : 240s))) { m_failed = {"subtitles.error.crashed", "sem resposta"}; break; }
                ready = m_ready;
                if (ready && !m_targetSent) { target = m_target; m_targetSent = true; }
                if (ready && !m_soundSent) { sound = m_sound; m_soundSent = true; }
            }
            if (!ready) continue;
            bool ok = target.empty() || helper->send(Packer(Msg::Target).put(target));
            if (sound) ok = ok && helper->send(Packer(Msg::Sound).put(sound->volume).put(sound->cutBackground));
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
                // Faltou memória na placa: abre de novo com mais na RAM. Em uso, só uma vez, para não ficar em laço.
                if (m_failed.first == "subtitles.error.memory" && m_level < (was ? 1 : 2)) {
                    ++m_level;
                    LOG_W("Legenda: faltou memoria na placa (" + m_failed.second + "); abrindo de novo, com mais na RAM");
                }
                // Uma queda isolada depois de funcionar: tenta mais uma vez, sem incomodar.
                else if (m_failed.first.empty() && was && Clock::now() - began > 60s && !m_crashes++) LOG_W("Legenda: o processo parou; abrindo de novo");
                // Se a escolha é da pessoa, o padrão assume.
                else if (useDefaults(m_failed.first, m_failed.second)) LOG_W("Legenda: o escolhido nao abriu (" + m_failed.first + ", " + m_failed.second + "); usando o padrao");
                else if (m_failed.first == "subtitles.model.unsupported") fail("subtitles.error.start", m_failed.second);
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
            if (m.get<uint32_t>() == kProtocol) { m_byPhrase |= m.get<bool>(); m_ready = true; }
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
        case Msg::Mode:
            m_shared = m.get<bool>() || m_shared;
            LOG_I("Legenda: " + m.text());
            break;
        case Msg::Phrase: {
            PhraseUpdate u = unpackPhrase(m);
            const unsigned source = m_audio.source();
            if (source != m_source) { m_source = source; m_timeline.clear(); }
            if (!m.ok || u.source != source || u.target != m_target || u.marks.empty()) break;   // do canal ou do idioma anterior
            const int late = int((m_audio.now() - u.marks.back().pts) / 1000);
            (u.translated ? m_stats.translateMs : m_stats.partialMs) = late;
            // A placa não deu conta: melhor pular para a fala atual. O modelo de trechos já escreve mais tarde,
            // e com um deles na RAM é atrasada ou nenhuma.
            if (late > (m_shared ? 20000 : m_byPhrase ? 8000 : u.final ? 5000 : 3000)) {
                m_skipped = Clock::now();
                break;
            }
            u.phrase += m_phraseBase;
            m_phraseTop = std::max(m_phraseTop, u.phrase);
            m_timeline.add(std::move(u));
            break;
        }
        case Msg::Language: {
            const auto source = m.get<unsigned>();
            const std::string language = m.text();
            m_heard = {source, language, m.text()};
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
    bool                    m_ready = false, m_targetSent = false, m_soundSent = false;
    CaptureSound            m_sound;
    std::optional<Clock::time_point> m_soundSave;   // quando guardar o som de captação, se mudou
    int                     m_crashes = 0;
    int                     m_level = 0;         // Files::level, depois de faltar memória na placa
    bool                    m_shared = false;    // o processo atual tem algum modelo na RAM: tudo demora mais
    Clock::time_point       m_alive;
    std::pair<std::string, std::string> m_failed;   // chave, detalhe técnico
    uint64_t                m_phraseBase = 0, m_phraseTop = 0;
    Stats                   m_stats;
    uint64_t                m_droppedPhrases = 0;
    bool                    m_byPhrase = false;   // quem ouve é o TinyASR ou um modelo que transcreve trechos
    Clock::time_point       m_skipped;   // a última vez que alguma fala ficou de fora
    mutable unsigned        m_source = 0;
    mutable Timeline        m_timeline;
    mutable Caption         m_last;

    Choice                  m_choices[2];        // por ModelKind
    std::string             m_llama;             // a versão baixada em uso; "" = a original
    bool                    m_llamaFailed = false;   // ela não abriu: nesta vez, vale a original
    RuntimeStatus           m_update;
    LlamaRelease            m_found;
    TinyStatus              m_tiny;              // sem as contas, que tiny() faz na hora
    std::vector<TinyFile>   m_tinyFiles;         // o programa, a base e os pacotes
    std::set<std::string>   m_tinyHere;          // os que estão no disco
    bool                    m_tinyFailed = false;   // ele não abriu: nesta vez, vale o padrão
    struct { unsigned source = 0; std::string language, missing; } m_heard;   // em "auto"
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
    p.tinyDir = util::narrow((dir / L"tinyasr").wstring());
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
