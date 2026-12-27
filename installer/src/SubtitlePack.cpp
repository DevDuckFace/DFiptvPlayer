#include "SubtitlePack.h"
#include "Watchdog.h"

#include "core/RunHidden.h"
#include "core/Sha256.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <set>

namespace fs = std::filesystem;

namespace dfiptv::setup {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::uint64_t kMargin = 300ull << 20;                 // folga no disco
constexpr double kRetryWaits[]  = {2, 5, 10, 20, 30};           // sem progresso; depois disso, desiste
constexpr std::uint64_t kProgress = 256 * 1024;                 // recebeu isto: a contagem recomeça

struct File {
    HANDLE h;
    explicit File(HANDLE x) : h(x) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { close(); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    void close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
};

struct Internet {
    HINTERNET h;
    explicit Internet(HINTERNET x) : h(x) {}
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
    ~Internet() { if (h) WinHttpCloseHandle(h); }
};

    std::atomic<bool>        m_done{false}, m_fired{false};
std::wstring header(HINTERNET req, DWORD which) {
    wchar_t buf[4096];
    DWORD size = sizeof buf;
    return WinHttpQueryHeaders(req, which, WINHTTP_HEADER_NAME_BY_INDEX, buf, &size, WINHTTP_NO_HEADER_INDEX) ? buf : L"";
}

std::uint64_t sizeOf(const fs::path& p) {
    std::error_code ec;
    const auto n = fs::file_size(p, ec);
    return ec ? 0 : n;
}

bool move(const fs::path& from, const fs::path& to) {
    // O antivírus costuma segurar por instantes o que acabou de ser gravado.
    for (int i = 0; i < 20; ++i) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) return false;
        Sleep(100);
    }
    return false;
}

fs::path sibling(const fs::path& dir, const wchar_t* suffix) { return fs::path(dir.wstring() + suffix); }

// Só um instalador mexe no pacote por vez. Some sozinha se ele cair.
HANDLE lockPack(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir.parent_path(), ec);
    return CreateFileW(sibling(dir, L".trava").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
}

bool diskFull(DWORD e) { return e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL; }

} // namespace

SubtitlePack::SubtitlePack(const fs::path& appDir, std::vector<PackItem> items, PackOptions options)
    : m_app(appDir), m_dir(subtitles::packDir(appDir)), m_items(std::move(items)), m_options(options) {
    rescan(Error::None);
}

SubtitlePack::~SubtitlePack() {
    cancel();
    std::lock_guard lock(m_jobMutex);
    if (m_thread.joinable()) m_thread.join();
}

Status SubtitlePack::status() const {
    std::lock_guard lock(m_mutex);
    return m_status;
}

void SubtitlePack::cancel() { m_cancel = true; }

void SubtitlePack::start() {
    std::lock_guard lock(m_jobMutex);
    {
        std::lock_guard s(m_mutex);
        if (m_status.busy()) return;
        m_status.state = State::Verifying;
        m_status.error = Error::None;
        m_status.httpStatus = 0;
    }
    if (m_thread.joinable()) m_thread.join();   // o trabalho anterior já terminou
    m_cancel = false;
    m_thread = std::thread([this] {
        try {
            download();
        } catch (const std::exception&) {
            rescan(Error::Disk);
        }
    });
}

void SubtitlePack::setState(State s) {
    std::lock_guard lock(m_mutex);
    m_status.state = s;
    m_status.idleSeconds = 0;
    if (s != State::Downloading) m_status.bytesPerSecond = 0;
}

void SubtitlePack::setError(Error e, int http) {
    std::lock_guard lock(m_mutex);
    m_status.error = e;
    m_status.httpStatus = http;
}

void SubtitlePack::rescan(Error keep, bool finished) {
    Status s;
    bool all = !m_items.empty(), any = false;
    for (const auto& item : m_items) {
        s.totalBytes += item.size;
        if (itemReady(item)) {
            s.doneBytes += item.size;
            any = true;
            continue;
        }
        all = false;
        const std::uint64_t part = std::min(sizeOf(partOf(item)), item.size);
        s.doneBytes += part;
        s.needBytes += item.size - part + item.unpacked;
        any = any || part > 0;
    }
    if (s.needBytes) s.needBytes += kMargin;
    ULARGE_INTEGER free{};
    fs::path at = m_dir;
    std::error_code ec;
    while (!fs::exists(at, ec) && at.has_relative_path()) at = at.parent_path();
    if (GetDiskFreeSpaceExW(at.c_str(), &free, nullptr, nullptr)) s.freeBytes = free.QuadPart;
    s.state = all ? State::Ready : any ? State::Paused : State::NotInstalled;
    s.error = keep;
    std::lock_guard lock(m_mutex);
    s.host = m_status.host;
    s.httpStatus = keep == Error::Server ? m_status.httpStatus : 0;
    if (!finished) s.state = m_status.state;   // quem espera o fim olha o estado
    m_status = s;
}

bool SubtitlePack::sleepFor(double seconds, bool countdown) {
    const auto end = Clock::now() + std::chrono::duration<double>(seconds);
    for (;;) {
        if (m_cancel) return false;
        const double left = std::chrono::duration<double>(end - Clock::now()).count();
        if (left <= 0) return true;
        if (countdown) {
            std::lock_guard lock(m_mutex);
            m_status.retryInSeconds = static_cast<int>(left) + 1;
        }
        Sleep(50);
    }
}

void SubtitlePack::download() {
    File lock(lockPack(m_dir));
    if (!lock) return rescan(GetLastError() == ERROR_SHARING_VIOLATION ? Error::Busy : Error::Disk);
    std::error_code ec;

    // O que já está instalado: confere de verdade. O que não bater é baixado de novo.
    setState(State::Verifying);
    for (const auto& item : m_items) {
        if (item.zip || !itemReady(item)) continue;
        const Check c = verify(item, itemDir(item) / item.file);
        if (m_cancel) return rescan(Error::None);
        if (c == Check::Unreadable) return rescan(Error::Disk);
        if (c == Check::Bad) fs::remove_all(itemDir(item), ec);
    }
    rescan(Error::None, false);
    const Status now = status();
    const bool complete = now.doneBytes == now.totalBytes;   // falta, no máximo, montar
    if (now.freeBytes < now.needBytes) return rescan(Error::NoSpace);
    if (!complete) setState(State::Downloading);
    fs::create_directories(m_dir / L"baixando", ec);   // sai no fim, com o que for antigo

    for (const auto& item : m_items) {
        if (itemReady(item)) continue;
        const fs::path part = partOf(item);
        for (int corrupt = 0;;) {
            int failures = 0;
            std::uint64_t before = sizeOf(part);
            Fetch r;
            while ((r = fetch(item, part)) == Fetch::Retry) {
                const std::uint64_t after = sizeOf(part);
                if (after >= before + kProgress) failures = 0;
                before = after;
                if (failures == static_cast<int>(std::size(kRetryWaits))) { r = Fetch::Fatal; break; }
                setState(State::Waiting);
                const double wait = kRetryWaits[failures++] * m_options.retryScale;
                if (!sleepFor(wait, true)) { r = Fetch::Cancelled; break; }
                setState(State::Downloading);
            }
            if (r == Fetch::Cancelled) return rescan(Error::None);
            if (r == Fetch::Fatal) return rescan(status().error);

            setError(Error::None);
            setState(State::Verifying);
            const Check c = verify(item, part);
            if (m_cancel) return rescan(Error::None);
            if (c == Check::Unreadable) return rescan(Error::Disk);
            if (c == Check::Good) break;
            fs::remove(part, ec);
            if (++corrupt == 2) return rescan(Error::Corrupt);
            rescan(Error::None, false);               // recomeça só este arquivo
            setState(State::Downloading);
        }
        setState(State::Installing);
        if (!install(item, part)) return rescan(status().error);
        setState(State::Downloading);
    }

    // Tudo pronto: fora o que é de versões antigas.
    std::set<fs::path> keep;
    for (const auto& item : m_items) keep.insert(itemDir(item));
    std::vector<fs::path> old;
    for (const auto& e : fs::directory_iterator(m_dir, ec))
        if (!keep.count(e.path())) old.push_back(e.path());
    for (const auto& p : old) fs::remove_all(p, ec);
    rescan(Error::None);
}

// Um pedido, desde o fim do que já existe em `part`. Segue redirecionamentos à mão, para o Range
// valer em cada um e nunca sair de https. Quem garante o conteúdo é o SHA256.
SubtitlePack::Fetch SubtitlePack::fetch(const PackItem& item, const fs::path& part) {
    std::uint64_t have = sizeOf(part);
    if (have == item.size) return Fetch::Ok;
    if (have > item.size) { std::error_code ec; fs::remove(part, ec); have = 0; }
    std::uint64_t othersDone = 0;   // bytes dos outros itens, para o progresso do pacote
    for (const auto& i : m_items)
        if (&i != &item)
            othersDone += itemReady(i) ? i.size : std::min(sizeOf(partOf(i)), i.size);

    Internet session(WinHttpOpen(L"DFiptvPlayer/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) { setError(Error::NoConnection); return Fetch::Retry; }
    const int stallMs = static_cast<int>(m_options.stallSeconds * 1000);
    WinHttpSetTimeouts(session.h, 15000, 15000, stallMs, stallMs);

    std::wstring url(item.url.begin(), item.url.end());
    for (int hop = 0; hop < 6; ++hop) {
        URL_COMPONENTS u{sizeof u};
        wchar_t host[256], path[4096];
        u.lpszHostName = host;  u.dwHostNameLength = static_cast<DWORD>(std::size(host));
        u.lpszUrlPath  = path;  u.dwUrlPathLength  = static_cast<DWORD>(std::size(path));
        const bool parsed = WinHttpCrackUrl(url.c_str(), 0, 0, &u) != FALSE;
        const bool https = parsed && u.nScheme == INTERNET_SCHEME_HTTPS;
        if (!parsed || (!https && !m_options.allowHttp)) { setError(Error::WrongContent); return Fetch::Fatal; }

        {
            std::lock_guard lock(m_mutex);
            m_status.host.clear();
            for (const wchar_t* c = host; *c; ++c) m_status.host += static_cast<char>(*c);   // nomes de servidor são ASCII
        }
        Internet conn(WinHttpConnect(session.h, host, u.nPort, 0));
        const HINTERNET req = conn.h ? WinHttpOpenRequest(conn.h, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                          WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)
                                     : nullptr;
        if (!req) { setError(Error::NoConnection); return Fetch::Retry; }
        Watchdog dog(m_cancel, m_options.stallSeconds, [this](int quiet, int left) {
            std::lock_guard lock(m_mutex);
            m_status.idleSeconds    = quiet;
            m_status.retryInSeconds = left;
            m_status.bytesPerSecond = 0;
        });   // dono de `req`; morre antes de `conn`
        dog.setRequest(req);
        DWORD off = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
        const std::wstring range = have ? L"Range: bytes=" + std::to_wstring(have) + L"-" : L"";
        if (!WinHttpSendRequest(req, have ? range.c_str() : WINHTTP_NO_ADDITIONAL_HEADERS, have ? static_cast<DWORD>(-1) : 0,
                                nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(req, nullptr)) {
            const DWORD e = GetLastError();
            if (m_cancel) return Fetch::Cancelled;
            setError(e == ERROR_WINHTTP_SECURE_FAILURE ? Error::Certificate : Error::NoConnection);
            return Fetch::Retry;
        }
        dog.touch();
        const int code = _wtoi(header(req, WINHTTP_QUERY_STATUS_CODE).c_str());
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            const std::wstring to = header(req, WINHTTP_QUERY_LOCATION);
            const std::wstring base = (https ? L"https://" : L"http://") + std::wstring(host) + L":" + std::to_wstring(u.nPort) + path;
            if (to.empty()) { setError(Error::WrongContent); return Fetch::Fatal; }
            if (to.find(L"://") != std::wstring::npos) url = to;
            else if (to[0] == L'/') url = base.substr(0, base.find(L'/', 8)) + to;
            else { setError(Error::WrongContent); return Fetch::Fatal; }
            continue;
        }
        if (code == 416) {   // o pedaço guardado não serve para o servidor
            std::error_code ec;
            fs::remove(part, ec);
            setError(Error::Interrupted);
            return Fetch::Retry;
        }
        if (code != 200 && code != 206) {
            setError(Error::Server, code);
            return code == 408 || code == 429 || code >= 500 ? Fetch::Retry : Fetch::Fatal;
        }
        // O tamanho total tem de ser o do arquivo; senão é outra coisa, e o que já baixou fica como está.
        std::uint64_t start = 0, total = 0;
        if (code == 206) {
            unsigned long long a = 0, b = 0, t = 0;
            if (swscanf_s(header(req, WINHTTP_QUERY_CONTENT_RANGE).c_str(), L"bytes %llu-%llu/%llu", &a, &b, &t) == 3) { start = a; total = t; }
        } else {
            total = _wcstoui64(header(req, WINHTTP_QUERY_CONTENT_LENGTH).c_str(), nullptr, 10);
        }
        if (total != item.size || (code == 206 && start != have)) {
            setError(Error::WrongContent);
            return Fetch::Fatal;
        }
        if (code == 200) have = 0;   // o servidor não continua: do começo

        File out(CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, have ? OPEN_ALWAYS : CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr));
        LARGE_INTEGER end{};
        if (!out || !SetFilePointerEx(out.h, end, nullptr, FILE_END)) { setError(Error::Disk); return Fetch::Fatal; }

        std::vector<char> buf(256 * 1024);
        auto mark = Clock::now();
        std::uint64_t markBytes = have;
        while (have < item.size) {
            DWORD got = 0;
            const bool ok = WinHttpReadData(req, buf.data(), static_cast<DWORD>(buf.size()), &got) != FALSE;
            if (m_cancel) return Fetch::Cancelled;
            if (!ok || got == 0 || dog.fired()) {
                setError(Error::Interrupted);
                return Fetch::Retry;
            }
            dog.touch();
            if (have + got > item.size) { setError(Error::WrongContent); return Fetch::Fatal; }
            DWORD wrote = 0;
            if (!WriteFile(out.h, buf.data(), got, &wrote, nullptr) || wrote != got) {
                setError(diskFull(GetLastError()) ? Error::NoSpace : Error::Disk);
                return Fetch::Fatal;
            }
            have += got;
            dog.touch();             // o disco lento não conta como conexão parada
            const double dt = std::chrono::duration<double>(Clock::now() - mark).count();
            std::lock_guard lock(m_mutex);
            m_status.doneBytes = othersDone + have;
            m_status.idleSeconds = 0;
            m_status.error = Error::None;
            if (dt >= 1.0) {
                const double now = static_cast<double>(have - markBytes) / dt;
                m_status.bytesPerSecond = m_status.bytesPerSecond > 0 ? m_status.bytesPerSecond * 0.7 + now * 0.3 : now;
                mark = Clock::now();
                markBytes = have;
            }
        }
        if (!FlushFileBuffers(out.h)) { setError(Error::Disk); return Fetch::Fatal; }
        return Fetch::Ok;
    }
    setError(Error::WrongContent);   // redirecionamentos demais
    return Fetch::Fatal;
}

// Lê do disco, não da rede: confere o que ficou gravado, inclusive de sessões anteriores.
SubtitlePack::Check SubtitlePack::verify(const PackItem& item, const fs::path& file) {
    File in(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    Sha256 sha;
    if (!in || !sha.open()) return Check::Unreadable;
    std::vector<char> buf(1 << 20);
    std::uint64_t done = 0;
    for (DWORD got = 0;; done += got) {
        if (!ReadFile(in.h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) return Check::Unreadable;
        if (got == 0) break;
        if (m_cancel || !sha.update(buf.data(), got)) return Check::Unreadable;
        std::lock_guard lock(m_mutex);
        m_status.verifyFraction = static_cast<double>(done + got) / static_cast<double>(item.size);
    }
    return done == item.size && sha.finish() == item.sha256 ? Check::Good : Check::Bad;
}

// Monta em <id>.tmp e só no fim troca o nome: a pasta <id> nunca existe pela metade.
bool SubtitlePack::install(const PackItem& item, const fs::path& part) {
    std::error_code ec;
    const fs::path dir = itemDir(item), tmp = sibling(dir, L".tmp");
    fs::remove_all(tmp, ec);
    fs::remove_all(dir, ec);
    if (!fs::create_directories(tmp, ec)) { setError(Error::Disk); return false; }
    if (item.zip) {
        wchar_t sys[MAX_PATH]{};
        GetSystemDirectoryW(sys, MAX_PATH);
        // Caminhos relativos: o tar.exe não abre os que têm letras fora da página de código do Windows.
        const int code = runHidden(fs::path(sys) / L"tar.exe",
                                   L"-xf \"baixando\\" + part.filename().wstring() + L"\" -C \"" + tmp.filename().wstring() + L"\" " +
                                       std::wstring(item.keep.begin(), item.keep.end()),
                                   5 * 60 * 1000, m_dir);
        if (code != 0) {
            fs::remove_all(tmp, ec);
            setError(Error::Extract);
            return false;
        }
    } else if (!move(part, tmp / item.file)) {
        setError(Error::Disk);
        return false;
    }
    if (!move(tmp, dir)) { setError(Error::Disk); return false; }
    if (item.zip) fs::remove(part, ec);
    return true;
}

} // namespace dfiptv::setup
