#pragma once
// O llama-server.exe oficial, aberto só para este processo: escuta apenas neste PC, numa porta
// sorteada, com uma chave nova a cada vez. Fica fora daqui para que a versão dele possa mudar
// sem depender das estruturas do llama.h, e para que ele aceite o formato de qualquer modelo.

#include "Speech.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <bcrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "bcrypt.lib")

namespace dfiptv::subtitles {

// Onde um modelo fica: inteiro na placa, o que couber nela e o resto na RAM, ou só no processador e na RAM.
enum class Place { Gpu, Shared, Ram };

class Server {
public:
    using Cancelled = std::function<bool()>;

    // Vale para todos os servidores deste processo; decidido antes de abrir o primeiro.
    struct Fit {
        Place first = Place::Gpu;            // por onde começar; se não abrir, passa ao seguinte
        std::function<uint64_t()> marginMb;  // em Shared: quanto deixar livre na placa
        std::function<void(const std::string& who, Place, bool opened)> tell = [](const std::string&, Place, bool) {};
    };
    static inline Fit fit;

    // Volta quando o modelo já está na placa.
    // `mmproj`: o segundo arquivo dos modelos que ouvem; vazio = sem ele. O detalhe das falhas
    // começa por quem falhou: é assim que o app sabe qual escolha deixar de lado. `context`: em tokens.
    Server(const std::wstring& dir, const std::wstring& model, const std::wstring& mmproj = {}, int context = 1024, bool speech = false) : m_who(speech ? "fala, servidor" : "servidor"), m_context(context) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        unsigned char random[24];
        if (BCryptGenRandom(nullptr, random, sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) throw Failure("subtitles.error.start", m_who + ": sem chave");
        for (const unsigned char b : random) for (const int n : {b >> 4, b & 15}) m_key += "0123456789abcdef"[n];

        // Fecha junto com este processo, seja como for que ele termine.
        m_job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

        s_jobs.push_back(m_job);

        // Falta de memória na placa não impede ninguém de rodar, só deixa mais lento. São sempre três
        // tentativas, também porque outro programa pode pegar a porta antes dele.
        for (int attempt = 0; attempt < 3; ++attempt) {
            m_place = Place(std::min(int(fit.first) + attempt, int(Place::Ram)));
            if (m_place != Place::Gpu) fit.tell(m_who, m_place, false);
            m_port = freePort();
            start(dir, model, mmproj);
            if (waitReady()) {
                SetPriorityClass(m_process, NORMAL_PRIORITY_CLASS);
                fit.tell(m_who, m_place, true);
                return;
            }
        }
        throw Failure("subtitles.model.unsupported", m_who + ": o modelo nao abriu");
    }
    Server(const Server&) = delete;   // vive até o fim do processo
    Server& operator=(const Server&) = delete;

    // Fecha já os que este processo abriu, para a memória deles voltar.
    static void stopAll() { for (const HANDLE job : s_jobs) TerminateJobObject(job, 1); }

    // `body` nulo = GET. Resposta nula = cancelado. Cancelar fecha a conexão, e o servidor para de gerar.
    nlohmann::json ask(const char* path, const nlohmann::json& body, const Cancelled& cancelled) {
        int status = 0;
        const std::string answer = request(path, body, cancelled, status);
        if (cancelled()) return {};
        if (status != 200) throw Failure("subtitles.error.crashed", m_who + ": " + path + ", codigo " + std::to_string(status));
        return nlohmann::json::parse(answer, nullptr, false);
    }

    // O modelo continua `prompt`. Os pedaços vêm um a um: é ao falhar em enviar o próximo que o
    // servidor percebe na hora que foi cancelado; esperando a resposta inteira, ele só confere a cada segundo.
    // `finished`: false = chegou ao limite sem terminar.
    std::string complete(const nlohmann::json& prompt, int limit, const std::vector<std::string>& stop, const Cancelled& cancelled, bool& finished) {
        int status = 0;
        const std::string answer = request("/completion", {{"prompt", prompt}, {"n_predict", limit}, {"temperature", 0},
            {"cache_prompt", true}, {"stop", stop}, {"stream", true}}, cancelled, status);
        finished = false;
        if (cancelled()) return {};
        if (status != 200) throw Failure("subtitles.error.crashed", m_who + ": /completion, codigo " + std::to_string(status));
        std::string out;
        for (size_t at = 0; at < answer.size();) {
            const size_t end = std::min(answer.find('\n', at), answer.size());
            if (answer.compare(at, 6, "data: ") == 0) {
                const auto part = nlohmann::json::parse(answer.substr(at + 6, end - at - 6), nullptr, false);
                if (part.is_object()) {
                    out += part.value("content", "");
                    if (part.value("stop", false)) finished = part.value("stop_type", "") != "limit";
                }
            }
            at = end + 1;
        }
        return out;
    }

private:
    static unsigned short freePort() {
        const SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a = address(0);
        int size = sizeof a;
        bind(s, reinterpret_cast<sockaddr*>(&a), size);
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &size);
        closesocket(s);
        return ntohs(a.sin_port);
    }
    static sockaddr_in address(unsigned short port) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return a;
    }

    void start(const std::wstring& dir, const std::wstring& model, const std::wstring& mmproj) {
        // --cache-ram 0: por padrão ele guardaria até 8 GB de conversas antigas na RAM.
        std::wstring cmd = L"\"" + dir + L"\\llama-server.exe\" -m \"" + model + L"\"" + (mmproj.empty() ? L"" : L" --mmproj \"" + mmproj + L"\"") + L" --host 127.0.0.1 --port " + std::to_wstring(m_port)
            + options() + L" -c " + std::to_wstring(m_context) + L" -b 512 -ub 512 -np 1 --threads-http 2 --cache-ram 0 --jinja --offline --no-slots --no-ui --log-disable";
        // A chave vai pelo ambiente, que os outros programas não veem na lista de processos. As
        // LLAMA_* que a pessoa tenha no Windows mudariam as opções daqui.
        std::wstring env;
        wchar_t* all = GetEnvironmentStringsW();
        for (const wchar_t* e = all; *e; e += wcslen(e) + 1)
            if (_wcsnicmp(e, L"LLAMA_", 6) != 0) env.append(e, wcslen(e) + 1);
        FreeEnvironmentStringsW(all);
        env += L"LLAMA_API_KEY=" + std::wstring(m_key.begin(), m_key.end()) + L'\0';
        env += L'\0';
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW((dir + L"\\llama-server.exe").c_str(), cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, env.data(), dir.c_str(), &si, &pi))
            throw Failure("subtitles.error.start", m_who + ": nao abriu, erro " + std::to_string(GetLastError()));
        if (!AssignProcessToJobObject(m_job, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 1);
            throw Failure("subtitles.error.start", m_who + ": sem job");
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        if (m_process) CloseHandle(m_process);
        m_process = pi.hProcess;
        m_pid = pi.dwProcessId;
    }

    std::wstring options() const {
        if (m_place == Place::Gpu) return L" -ngl 99 -t 2 -tb 2 --load-mode none -fit off";
        const std::wstring n = std::to_wstring(std::min(4, cores())), threads = L" -t " + n + L" -tb " + n;
        // mmap: o Windows pode soltar páginas do modelo se a RAM apertar.
        if (m_place == Place::Ram) return L" -ngl 0 -dev none --no-mmproj-offload --load-mode mmap -fit off" + threads;
        return L" -ngl auto --load-mode none -fit on -fitc 1024 -fitt " + std::to_wstring(fit.marginMb ? fit.marginMb() : 256) + threads;
    }
    static int cores() {   // processadores físicos
        DWORD size = 0;
        GetLogicalProcessorInformation(nullptr, &size);
        std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> all(size / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
        if (all.empty() || !GetLogicalProcessorInformation(all.data(), &size)) return 2;
        return std::max(1, int(std::count_if(all.begin(), all.end(), [](const auto& i) { return i.Relationship == RelationProcessorCore; })));
    }

    bool waitReady() {
        while (WaitForSingleObject(m_process, 30) == WAIT_TIMEOUT) {
            if (!listening()) continue;
            int status = 0;
            request("/health", nullptr, [] { return false; }, status);
            if (status == 200) return true;
        }
        return false;
    }

    // Quem escuta na porta é mesmo o processo que abrimos? Só então a chave e o texto vão para lá.
    bool listening() const {
        ULONG size = 0;
        GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
        std::vector<char> data(size + 4096);
        size = ULONG(data.size());
        if (GetExtendedTcpTable(data.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0)) return false;
        const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(data.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i)
            if (ntohs(u_short(table->table[i].dwLocalPort)) == m_port && table->table[i].dwOwningPid == m_pid) return true;
        return false;
    }

    std::string request(const char* path, const nlohmann::json& body, const Cancelled& cancelled, int& status) const {
        struct Socket { SOCKET s; ~Socket() { closesocket(s); } } c{socket(AF_INET, SOCK_STREAM, 0)};
        const sockaddr_in to = address(m_port);
        if (WaitForSingleObject(m_process, 0) != WAIT_TIMEOUT || connect(c.s, reinterpret_cast<const sockaddr*>(&to), sizeof to)) return {};
        const BOOL now = TRUE;
        setsockopt(c.s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&now), sizeof now);
        const std::string data = body.is_null() ? "" : body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        const std::string all = std::string(body.is_null() ? "GET " : "POST ") + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\nAuthorization: Bearer " + m_key
            + "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(data.size()) + "\r\n\r\n" + data;
        for (size_t at = 0; at < all.size();) {
            const int n = send(c.s, all.data() + at, int(all.size() - at), 0);
            if (n <= 0) return {};
            at += size_t(n);
        }
        std::string in;
        const std::chrono::seconds limit(m_place == Place::Gpu ? 60 : 180);
        for (const auto began = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - began < limit;) {
            if (cancelled()) return {};
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(c.s, &ready);
            const timeval wait{0, 10'000};
            if (select(0, &ready, nullptr, nullptr, &wait) <= 0) continue;
            char buf[16384];
            const int n = recv(c.s, buf, sizeof buf, 0);
            if (n > 0) { in.append(buf, size_t(n)); continue; }
            const size_t head = in.find("\r\n\r\n");   // com "Connection: close", o fim da conexão é o fim da resposta
            if (n < 0 || head == std::string::npos || in.size() < 12) return {};
            status = std::atoi(in.c_str() + 9);
            std::string headers = in.substr(0, head);
            for (char& ch : headers) if (ch >= 'A' && ch <= 'Z') ch += 32;
            if (headers.find("transfer-encoding: chunked") == std::string::npos) return in.substr(head + 4);
            std::string out;
            for (size_t at = head + 4; at < in.size();) {   // tamanho em hexadecimal, linha, pedaço, linha
                const size_t line = in.find("\r\n", at);
                const size_t part = std::strtoul(in.c_str() + at, nullptr, 16);
                if (line == std::string::npos || !part || part > in.size() - line - 2) break;
                out.append(in, line + 2, part);
                at = line + 2 + part + 2;
            }
            return out;
        }
        return {};
    }

    std::string    m_who, m_key;
    int            m_context;
    unsigned short m_port = 0;
    HANDLE         m_job = nullptr, m_process = nullptr;
    static inline std::vector<HANDLE> s_jobs;
    Place          m_place = Place::Gpu;
    DWORD          m_pid = 0;
};

} // namespace dfiptv::subtitles
