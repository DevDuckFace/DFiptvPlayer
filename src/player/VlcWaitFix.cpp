#include "player/VlcWaitFix.h"
#include "core/Log.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>

namespace dfiptv::player {

namespace {

// Cabecalho da libvlccore.dll oficial, 3.0.24 de 64 bits.
constexpr DWORD kTimestamp = 0xAC48AC40, kImageSize = 0x2E8000, kChecksum = 0x2EDC17;

struct Image {
    BYTE* base;
    BYTE* codeEnd = nullptr;
    BYTE* code    = nullptr;

    bool isKnownVersion() {
        const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt->FileHeader.TimeDateStamp != kTimestamp ||
            nt->OptionalHeader.SizeOfImage != kImageSize || nt->OptionalHeader.CheckSum != kChecksum) return false;
        const auto* section = IMAGE_FIRST_SECTION(nt);   // .text
        code    = base + section->VirtualAddress;
        codeEnd = code + section->Misc.VirtualSize;
        return (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    }
    bool isCode(const void* p, size_t n) const {
        return p >= code && static_cast<const BYTE*>(p) + n <= codeEnd;
    }

    // Ponteiro que vlc_cond_signal/vlc_cond_broadcast usam para acordar quem espera:
    //   lock or dword ptr [rcx],1 ; jmp L      L: rex.w jmp qword ptr [ponteiro]
    void** wakePointer(const char* function) const {
        auto* p = reinterpret_cast<BYTE*>(GetProcAddress(reinterpret_cast<HMODULE>(base), function));
        static constexpr BYTE kHead[] = {0xF0, 0x83, 0x09, 0x01, 0xE9}, kJump[] = {0x48, 0xFF, 0x25};
        std::int32_t offset;
        if (!p || !isCode(p, 9) || std::memcmp(p, kHead, sizeof kHead) != 0) return nullptr;
        std::memcpy(&offset, p + 5, 4);
        p += 9 + offset;
        if (!isCode(p, 7) || std::memcmp(p, kJump, sizeof kJump) != 0) return nullptr;
        std::memcpy(&offset, p + 3, 4);
        return reinterpret_cast<void**>(p + 7 + offset);
    }
};

// Dados comuns da propria DLL, ja gravaveis: nenhuma protecao de pagina e alterada.
bool isWritableData(void** slots, size_t count, const Image& image) {
    MEMORY_BASIC_INFORMATION info{};
    return reinterpret_cast<std::uintptr_t>(slots) % sizeof(void*) == 0 &&
           VirtualQuery(slots, &info, sizeof info) && info.AllocationBase == image.base &&
           (info.Protect == PAGE_READWRITE || info.Protect == PAGE_WRITECOPY) &&
           reinterpret_cast<BYTE*>(slots + count) <= static_cast<BYTE*>(info.BaseAddress) + info.RegionSize;
}

// "" = aplicada; senao, por que nao.
std::string apply(HMODULE libvlccore) {
    if (std::wcsstr(GetCommandLineW(), kOriginalWaitsArg)) return "desligada por argumento";
    if (!libvlccore) return "libvlccore nao carregada";

    Image image{reinterpret_cast<BYTE*>(libvlccore)};
    if (!image.isKnownVersion()) return "libvlccore nao e a 3.0.24 oficial";

    // Os tres ponteiros sao vizinhos: acordar um, acordar todos, esperar. Na emulacao os
    // dois primeiros sao a mesma funcao.
    void** slots = image.wakePointer("vlc_cond_signal");
    if (!slots || image.wakePointer("vlc_cond_broadcast") != slots + 1 || !isWritableData(slots, 3, image) ||
        slots[0] != slots[1] || slots[2] == slots[0] || !image.isCode(slots[0], 1) || !image.isCode(slots[2], 1))
        return "formato inesperado";

    const HMODULE windows = GetModuleHandleW(L"kernelbase.dll");
    void* native[3] = {};
    const char* names[3] = {"WakeByAddressSingle", "WakeByAddressAll", "WaitOnAddress"};
    for (int i = 0; i < 3; ++i) {
        native[i] = windows ? reinterpret_cast<void*>(GetProcAddress(windows, names[i])) : nullptr;
        if (!native[i]) return "Windows sem WaitOnAddress";
    }
    for (int i = 0; i < 3; ++i) slots[i] = native[i];
    return {};
}

} // namespace

bool useNativeVlcWaits(HINSTANCE__* libvlccore) {
    const std::string problem = apply(libvlccore);
    LOG_I("VlcWaitFix: " + (problem.empty() ? std::string("espera nativa do Windows ativa") : "inativa: " + problem));
    return problem.empty();
}

} // namespace dfiptv::player
