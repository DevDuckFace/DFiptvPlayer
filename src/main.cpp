#include "app/App.h"
#include "core/Log.h"

#include <windows.h>
#include <exception>

// Ask hybrid-graphics laptops (NVIDIA Optimus / AMD switchable) for the
// discrete GPU. Otherwise the app lands on the integrated chip, which is much
// weaker at decoding several 1080p60 streams at once. The drivers look these
// exported symbols up in the executable.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement                  = 0x00000001;
__declspec(dllexport) int   AmdPowerXpressRequestHighPerformance = 1;
}

#include <dbghelp.h>
#include <cstdio>
#pragma comment(lib, "dbghelp.lib")

// Crash handler: grava um minidump em %LOCALAPPDATA%\DFiptvPlayer\crash\ para
// que um próximo crash venha com a pilha (o PDB do Release vem junto no build).
static LONG WINAPI writeCrashDump(EXCEPTION_POINTERS* ep) {
    wchar_t local[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) == 0) return EXCEPTION_CONTINUE_SEARCH;
    const std::wstring base = std::wstring(local) + L"\\DFiptvPlayer";
    CreateDirectoryW(base.c_str(), nullptr);
    const std::wstring dir = base + L"\\crash";
    CreateDirectoryW(dir.c_str(), nullptr);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t name[MAX_PATH] = {};
    swprintf(name, MAX_PATH, L"\\crash_%04d%02d%02d_%02d%02d%02d_%lu.dmp", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
    HANDLE file = CreateFileW((dir + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = ep;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
                          &mei, nullptr, nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// Entry point is mainCRTStartup (see CMakeLists) even though the binary is
// linked as /SUBSYSTEM:WINDOWS, so no console window appears.
int main(int, char**) {
    // Per-monitor DPI awareness keeps the UI crisp on scaled displays.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetUnhandledExceptionFilter(writeCrashDump);

    // Lets the installer and uninstaller see that the app is open, so they do
    // not try to replace files it has loaded. Released when the process ends.
    HANDLE runningMutex = CreateMutexW(nullptr, FALSE, L"DFiptvPlayerRunning");
    (void)runningMutex;

    try {
        dfiptv::App app;
        if (!app.init()) {
            MessageBoxW(nullptr,
                        L"DF IPTV Player could not start.\r\n"
                        L"See dfiptv.log in %LOCALAPPDATA%\\DFiptvPlayer for details.",
                        L"DF IPTV Player", MB_ICONERROR | MB_OK);
            return 1;
        }
        int code = app.run();
        app.shutdown();
        return code;
    } catch (const std::exception& e) {
        LOG_E(std::string("fatal: ") + e.what());
        MessageBoxA(nullptr, e.what(), "DF IPTV Player - fatal error", MB_ICONERROR | MB_OK);
        return 1;
    }
}
