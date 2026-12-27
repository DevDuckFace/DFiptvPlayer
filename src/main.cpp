#include "app/App.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Util.h"
#include "core/VlcLoader.h"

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

// Pilha em texto ("modulo+deslocamento" por linha), só com Win32 e sem alocar:
// funciona mesmo com a memória corrompida, quando o minidump sai vazio.
static void writeCrashStack(HANDLE file, const EXCEPTION_POINTERS* ep) {
    char line[600];
    DWORD written = 0;
    int n = wsprintfA(line, "codigo %08lX thread %lu\r\n", ep->ExceptionRecord->ExceptionCode, GetCurrentThreadId());
    WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);
    CONTEXT ctx = *ep->ContextRecord;
    for (int depth = 0; depth < 48 && ctx.Rip; ++depth) {
        MEMORY_BASIC_INFORMATION mbi{};
        char module[MAX_PATH] = "?";
        VirtualQuery(reinterpret_cast<void*>(ctx.Rip), &mbi, sizeof(mbi));
        if (mbi.AllocationBase) GetModuleFileNameA(static_cast<HMODULE>(mbi.AllocationBase), module, MAX_PATH);
        const char* base = strrchr(module, '\\');
        const auto offset = ctx.Rip - reinterpret_cast<DWORD64>(mbi.AllocationBase);
        n = wsprintfA(line, "%s+%08lX\r\n", base ? base + 1 : module, static_cast<DWORD>(offset));
        WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);

        DWORD64 image = 0;
        if (PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr)) {
            void* data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fn, &ctx, &data, &frame, nullptr);
        } else {   // folha: o retorno está no topo da pilha
            ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        }
    }
    FlushFileBuffers(file);
}

constexpr DWORD kHeapCorruption = 0xC0000374;

static LONG WINAPI writeCrashDump(EXCEPTION_POINTERS* ep) {
    // Só buffers fixos: com a memória corrompida, alocar poderia travar o processo.
    static LONG entered = 0;
    if (InterlockedExchange(&entered, 1)) return EXCEPTION_CONTINUE_SEARCH;
    static wchar_t local[MAX_PATH], path[MAX_PATH * 2], textPath[MAX_PATH * 2];
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return EXCEPTION_CONTINUE_SEARCH;
    swprintf(path, MAX_PATH * 2, L"%ls\\DFiptvPlayer", local);
    CreateDirectoryW(path, nullptr);
    wcscat_s(path, L"\\crash");
    CreateDirectoryW(path, nullptr);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    swprintf(path, MAX_PATH * 2, L"%ls\\DFiptvPlayer\\crash\\crash_%04d%02d%02d_%02d%02d%02d_%lu.dmp", local, st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
    swprintf(textPath, MAX_PATH * 2, L"%ls.txt", path);
    HANDLE text = CreateFileW(textPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (text != INVALID_HANDLE_VALUE) {
        writeCrashStack(text, ep);
        CloseHandle(text);
    }
    if (ep->ExceptionRecord->ExceptionCode == kHeapCorruption) return EXCEPTION_CONTINUE_SEARCH;   // o dump usaria o heap
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;

    // Outra thread grava: a que caiu pode estar sem pilha. Se o formato completo
    // falhar (memória corrompida), tenta o básico, que ainda traz as pilhas.
    struct Job { HANDLE file; DWORD thread; EXCEPTION_POINTERS* ep; } job{file, GetCurrentThreadId(), ep};
    HANDLE writer = CreateThread(nullptr, 0, [](void* arg) -> DWORD {
        auto* j = static_cast<Job*>(arg);
        MINIDUMP_EXCEPTION_INFORMATION mei{j->thread, j->ep, FALSE};
        const auto rich = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory);
        for (MINIDUMP_TYPE type : {rich, MiniDumpNormal}) {
            SetFilePointer(j->file, 0, nullptr, FILE_BEGIN);
            SetEndOfFile(j->file);
            if (MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), j->file, type, &mei, nullptr, nullptr)) break;
        }
        return 0;
    }, &job, 0, nullptr);
    if (writer) {
        WaitForSingleObject(writer, 15000);
        CloseHandle(writer);
    }
    CloseHandle(file);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Entry point is mainCRTStartup (see CMakeLists) even though the binary is
// linked as /SUBSYSTEM:WINDOWS, so no console window appears.
int main(int, char**) {
    // Per-monitor DPI awareness keeps the UI crisp on scaled displays.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetUnhandledExceptionFilter(writeCrashDump);
    // Memória corrompida encerra o processo sem passar pelo filtro acima.
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* e) -> LONG {
        if (e->ExceptionRecord->ExceptionCode == kHeapCorruption) writeCrashDump(e);
        return EXCEPTION_CONTINUE_SEARCH;
    });

    // Lets the installer and uninstaller see that the app is open, so they do
    // not try to replace files it has loaded. Released when the process ends.
    HANDLE runningMutex = CreateMutexW(nullptr, FALSE, L"DFiptvPlayerRunning");
    (void)runningMutex;

    try {
        dfiptv::i18n::setLanguage(dfiptv::i18n::systemLanguage());   // até a Config ser lida
        const bool vlcReady = dfiptv::loadVlc();   // antes de qualquer chamada à libVLC (delay-load)
        dfiptv::App app;
        if (!vlcReady || !app.init()) {
            MessageBoxW(nullptr, dfiptv::util::widen(dfiptv::i18n::tr("app.start_failed")).c_str(),
                        L"DF IPTV Player", MB_ICONERROR | MB_OK);
            return 1;
        }
        int code = app.run();
        app.shutdown();
        // Encerra aqui, sem destruir os objetos estáticos: ainda pode haver download
        // de logo em outra thread, e ela usaria memória já liberada (crash ao fechar).
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
        return code;
    } catch (const std::exception& e) {
        LOG_E(std::string("fatal: ") + e.what());
        MessageBoxW(nullptr, dfiptv::util::widen(e.what()).c_str(), dfiptv::util::widen(dfiptv::i18n::tr("app.fatal_title")).c_str(),
                    MB_ICONERROR | MB_OK);
        return 1;
    }
}
