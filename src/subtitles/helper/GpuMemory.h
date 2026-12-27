#pragma once
// Memória livre de uma placa contando o que todos os programas usam. O Vulkan só informa o
// orçamento deste processo: com 20 canais abertos, dizia haver 1 GB a mais do que havia.

#include <windows.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <optional>
#include <string>
#include <vector>

namespace dfiptv::subtitles {

// Bytes de memória dedicada em uso no adaptador, pelo mesmo contador do Gerenciador de Tarefas.
inline std::optional<uint64_t> dedicatedUsage(const LUID& luid) {
    const HMODULE pdh = LoadLibraryExW(L"pdh.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!pdh) return {};
    const auto open = reinterpret_cast<decltype(&PdhOpenQueryW)>(GetProcAddress(pdh, "PdhOpenQueryW"));
    const auto add = reinterpret_cast<decltype(&PdhAddEnglishCounterW)>(GetProcAddress(pdh, "PdhAddEnglishCounterW"));
    const auto collect = reinterpret_cast<decltype(&PdhCollectQueryData)>(GetProcAddress(pdh, "PdhCollectQueryData"));
    const auto values = reinterpret_cast<decltype(&PdhGetFormattedCounterArrayW)>(GetProcAddress(pdh, "PdhGetFormattedCounterArrayW"));
    const auto close = reinterpret_cast<decltype(&PdhCloseQuery)>(GetProcAddress(pdh, "PdhCloseQuery"));
    if (!open || !add || !collect || !values || !close) return {};

    PDH_HQUERY query = nullptr;
    if (open(nullptr, 0, &query) != ERROR_SUCCESS) return {};
    std::optional<uint64_t> used;
    PDH_HCOUNTER counter = nullptr;
    DWORD size = 0, count = 0;
    if (add(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &counter) == ERROR_SUCCESS && collect(query) == ERROR_SUCCESS
        && values(counter, PDH_FMT_LARGE, &size, &count, nullptr) == static_cast<PDH_STATUS>(PDH_MORE_DATA)) {
        std::vector<uint64_t> buffer(size / sizeof(uint64_t) + 1);
        const auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        wchar_t name[48];
        swprintf_s(name, L"luid_0x%08lX_0x%08lX_", static_cast<unsigned long>(luid.HighPart), luid.LowPart);
        if (values(counter, PDH_FMT_LARGE, &size, &count, items) == ERROR_SUCCESS)
            for (DWORD i = 0; i < count; ++i)
                if (!_wcsnicmp(items[i].szName, name, wcslen(name)) && items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA)
                    used = used.value_or(0) + static_cast<uint64_t>(items[i].FmtValue.largeValue);
    }
    close(query);
    return used;
}

// `name` é o nome da placa no Vulkan, quase sempre igual ao do Windows (um driver modificado pode
// trocar um deles). Sem nome igual, serve a única placa com memória própria. Vazio quando não dá
// para saber: aí vale o número do Vulkan, para nunca recusar por engano.
inline std::optional<uint64_t> freeDedicated(const std::wstring& name) {
    const HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto create = dxgi ? reinterpret_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    IDXGIFactory1* factory = nullptr;
    if (!create || FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return {};
    std::vector<DXGI_ADAPTER_DESC1> same, dedicated;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            if (name == desc.Description) same.push_back(desc);
            if (desc.DedicatedVideoMemory > (size_t(1) << 30)) dedicated.push_back(desc);
        }
        adapter->Release();
    }
    factory->Release();
    if (same.empty() && dedicated.size() == 1) same = dedicated;
    std::optional<uint64_t> best;   // duas placas iguais: a mais livre
    for (const auto& desc : same) {
        const uint64_t total = desc.DedicatedVideoMemory;
        if (const auto used = dedicatedUsage(desc.AdapterLuid)) best = std::max(best.value_or(0), total > *used ? total - *used : 0);
    }
    return best;
}

} // namespace dfiptv::subtitles
