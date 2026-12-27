#pragma once
// Todos os textos do instalador e do desinstalador. Um idioma novo é uma coluna a mais em
// texts.inc, um valor em Lang e uma linha em kLangs.

#include <windows.h>

#include <cmath>
#include <initializer_list>
#include <string>

namespace dfiptv::setup {

enum class Lang { Pt, En, Zh, Ru, Count };

struct LangInfo { const wchar_t* code; const wchar_t* name; WORD primary; const wchar_t* decimal; };
inline constexpr LangInfo kLangs[] = {   // mesmos códigos do config.json do app
    {L"pt", L"Português", LANG_PORTUGUESE, L","},
    {L"en", L"English",   LANG_ENGLISH,    L"."},
    {L"zh", L"中文",       LANG_CHINESE,    L"."},
    {L"ru", L"Русский",   LANG_RUSSIAN,    L","},
};
static_assert(std::size(kLangs) == static_cast<size_t>(Lang::Count));

enum class Txt {
#define TEXT_ROW(key, ...) key,
#include "texts.inc"
#undef TEXT_ROW
};

inline Lang g_lang = Lang::En;

inline const wchar_t* tr(Txt t) {
    static constexpr const wchar_t* rows[][static_cast<size_t>(Lang::Count)] = {
#define TEXT_ROW(key, ...) {__VA_ARGS__},
#include "texts.inc"
#undef TEXT_ROW
    };
    return rows[static_cast<size_t>(t)][static_cast<size_t>(g_lang)];
}

// Troca {0}, {1}... pelos argumentos.
inline std::wstring tr(Txt t, std::initializer_list<std::wstring> args) {
    std::wstring s = tr(t);
    int n = 0;
    for (const auto& a : args) {
        const std::wstring mark = L"{" + std::to_wstring(n++) + L"}";
        if (const size_t p = s.find(mark); p != std::wstring::npos) s.replace(p, 3, a);
    }
    return s;
}

// "pt", "en", "zh" ou "ru"; false se for outro.
inline bool langFromCode(const std::wstring& code, Lang& out) {
    for (size_t i = 0; i < std::size(kLangs); ++i)
        if (_wcsicmp(code.c_str(), kLangs[i].code) == 0) { out = static_cast<Lang>(i); return true; }
    return false;
}

inline Lang systemLang() {
    const WORD primary = PRIMARYLANGID(GetUserDefaultUILanguage());
    for (size_t i = 0; i < std::size(kLangs); ++i)
        if (kLangs[i].primary == primary) return static_cast<Lang>(i);
    return Lang::En;
}

// `up`: arredonda para cima, para o que falta baixar ou caber no disco.
inline std::wstring sizeText(unsigned long long bytes, bool up = false) {
    wchar_t buf[64];
    const bool gb = bytes >= (1ull << 30);
    double value = static_cast<double>(bytes) / (gb ? 1073741824.0 : 1048576.0);
    if (up) value = gb ? std::ceil(value * 10) / 10 : std::ceil(value);
    swprintf_s(buf, gb ? L"%.1f" : L"%.0f", value);
    std::wstring s = buf;
    if (const size_t p = s.find(L'.'); p != std::wstring::npos) s.replace(p, 1, kLangs[static_cast<size_t>(g_lang)].decimal);
    return s + (g_lang == Lang::Ru ? (gb ? L"\u00A0ГБ" : L"\u00A0МБ") : (gb ? L"\u00A0GB" : L"\u00A0MB"));
}

} // namespace dfiptv::setup
