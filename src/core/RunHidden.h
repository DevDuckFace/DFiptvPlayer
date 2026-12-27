#pragma once
// Roda um programa escondido e espera. O processo morre junto com este.
// Devolve o código de saída, ou kNotFinished se não abriu ou passou do tempo.
// `cwd`: pasta de trabalho; vazia = a do programa. Usado pelo app e pelo instalador.

#include <windows.h>

#include <climits>
#include <filesystem>
#include <string>

namespace dfiptv {

inline constexpr int kNotFinished = INT_MIN;

inline int runHidden(const std::filesystem::path& exe, const std::wstring& args, unsigned timeoutMs,
                     const std::filesystem::path& cwd = {}) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                        (cwd.empty() ? exe.parent_path() : cwd).c_str(), &si, &pi))
        return kNotFinished;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    int result = kNotFinished;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0) {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        result = static_cast<int>(code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    return result;
}

} // namespace dfiptv
