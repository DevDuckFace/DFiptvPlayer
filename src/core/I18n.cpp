#include "core/I18n.h"

#include <windows.h>

#include <algorithm>

#include <array>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dfiptv::i18n {

namespace {

constexpr int kCount = static_cast<int>(Lang::Count);

struct Row { const char* key; const char* text; };
#define T(key, text) {key, text},
constexpr Row kPt[] = {
#include "core/lang/pt.inc"
};
constexpr Row kEn[] = {
#include "core/lang/en.inc"
};
constexpr Row kEs[] = {
#include "core/lang/es.inc"
};
constexpr Row kFr[] = {
#include "core/lang/fr.inc"
};
constexpr Row kDe[] = {
#include "core/lang/de.inc"
};
constexpr Row kIt[] = {
#include "core/lang/it.inc"
};
constexpr Row kTr[] = {
#include "core/lang/tr.inc"
};
constexpr Row kRu[] = {
#include "core/lang/ru.inc"
};
constexpr Row kZh[] = {
#include "core/lang/zh.inc"
};
#undef T

// `group`: separador de milhar.
struct Info { const char* code; const char* name; const char* group; WORD primary; };
constexpr Info kInfo[kCount] = {
    {"pt", "Português", ".", LANG_PORTUGUESE},      {"en", "English", ",", LANG_ENGLISH},
    {"es", "Español", ".", LANG_SPANISH},           {"fr", "Français", "\u00A0", LANG_FRENCH},
    {"de", "Deutsch", ".", LANG_GERMAN},            {"it", "Italiano", ".", LANG_ITALIAN},
    {"tr", "Türkçe", ".", LANG_TURKISH},            {"ru", "Русский", "\u00A0", LANG_RUSSIAN},
    {"zh", "中文", ",", LANG_CHINESE},
};

std::atomic<int> g_lang{static_cast<int>(Lang::En)};

using Table = std::unordered_map<std::string_view, std::array<const char*, kCount>>;
const Table& table() {
    static const Table t = [] {
        Table out;
        const auto add = [&](Lang lang, const auto& rows) {
            for (const Row& r : rows) out[r.key][static_cast<std::size_t>(lang)] = r.text;
        };
        add(Lang::Pt, kPt); add(Lang::En, kEn); add(Lang::Es, kEs);
        add(Lang::Fr, kFr); add(Lang::De, kDe); add(Lang::It, kIt);
        add(Lang::Tr, kTr); add(Lang::Ru, kRu); add(Lang::Zh, kZh);
        return out;
    }();
    return t;
}

// Texto do idioma, ou nullptr. `fallback`: usa o inglês se faltar.
const char* find(std::string_view key, int lang, bool fallback) {
    const auto it = table().find(key);
    if (it == table().end()) return nullptr;
    const char* own = it->second[static_cast<std::size_t>(lang)];
    return own || !fallback ? own : it->second[static_cast<std::size_t>(Lang::En)];
}

const char* pluralSuffix(int lang, uint64_t n) {
    switch (static_cast<Lang>(lang)) {
        case Lang::Zh: return ".other";
        case Lang::Fr: return n <= 1 ? ".one" : ".other";
        case Lang::Ru:
            if (n % 10 == 1 && n % 100 != 11) return ".one";
            if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 12 || n % 100 > 14)) return ".few";
            return ".other";
        default: return n == 1 ? ".one" : ".other";
    }
}

std::string group(uint64_t n, int lang) {
    std::string s = std::to_string(n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<std::size_t>(i), kInfo[lang].group);
    return s;
}

// Mensagem guardada: \x01 chave (\x1F [\x02 se número] argumento)*
constexpr char kStart = '\x01', kSep = '\x1F', kNumber = '\x02';

} // namespace

void setLanguage(Lang lang) { if (lang < Lang::Count) g_lang = static_cast<int>(lang); }
Lang language() { return static_cast<Lang>(g_lang.load()); }
const char* code(Lang lang) { return kInfo[static_cast<int>(lang)].code; }
const char* nativeName(Lang lang) { return kInfo[static_cast<int>(lang)].name; }

bool fromCode(const std::string& c, Lang& out) {
    for (int i = 0; i < kCount; ++i)
        if (c == kInfo[i].code) { out = static_cast<Lang>(i); return true; }
    return false;
}

Lang systemLanguage() {
    const WORD primary = PRIMARYLANGID(GetUserDefaultUILanguage());
    for (int i = 0; i < kCount; ++i)
        if (primary == kInfo[i].primary) return static_cast<Lang>(i);
    return Lang::En;
}

const char* tr(const char* key) {
    const char* t = find(key, g_lang, true);
    return t ? t : key;
}

std::string encode(const char* key, std::initializer_list<Arg> args) {
    std::string out(1, kStart);
    out += key;
    for (const Arg& a : args) {
        out += kSep;
        if (a.number) out += kNumber;
        out += a.text;
    }
    return out;
}

std::string text(const std::string& m) {
    if (m.empty() || m[0] != kStart) return m;
    const int lang = g_lang;
    std::vector<std::string> parts;
    for (std::size_t p = 1; p <= m.size();) {
        const std::size_t e = (std::min)(m.find(kSep, p), m.size());
        parts.push_back(m.substr(p, e - p));
        p = e + 1;
    }
    const std::string key = parts[0];
    std::string out;
    const char* t = find(key, lang, true);
    for (std::size_t i = 1; i < parts.size(); ++i) {
        if (parts[i].empty() || parts[i][0] != kNumber) continue;
        const uint64_t n = std::strtoull(parts[i].c_str() + 1, nullptr, 10);
        if (!t) {   // primeiro número: escolhe a forma do plural
            t = find(key + pluralSuffix(lang, n), lang, false);
            if (!t) t = find(key + ".other", lang, false);
            if (!t) t = find(key + pluralSuffix(static_cast<int>(Lang::En), n), static_cast<int>(Lang::En), false);
        }
        parts[i] = group(n, lang);
    }
    if (!t) return key;
    for (const char* c = t; *c; ++c) {
        if (c[0] == '{' && c[1] >= '0' && c[1] <= '9' && c[2] == '}') {
            const std::size_t i = static_cast<std::size_t>(c[1] - '0') + 1;
            if (i < parts.size()) out += parts[i];
            c += 2;
        } else {
            out += *c;
        }
    }
    return out;
}

std::string number(uint64_t n) { return group(n, g_lang); }

const std::string& allText(Lang lang) {
    static const std::array<std::string, kCount> all = [] {
        std::array<std::string, kCount> out;
        for (const auto& [key, texts] : table())
            for (std::size_t i = 0; i < out.size(); ++i)
                if (texts[i]) out[i] += texts[i];
        for (int i = 0; i < kCount; ++i) out[static_cast<std::size_t>(i)] += kInfo[i].name;
        return out;
    }();
    return all[static_cast<std::size_t>(lang)];
}

// ---------------------------------------------------------------------------
// Nomes de idiomas
// ---------------------------------------------------------------------------
namespace {

std::wstring wide(const std::string& s) {
    std::wstring w(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
    return w;
}
std::string utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.pop_back();
    return s;
}

// int32_t uloc_getDisplayName(locale, inLocale, UChar* out, int32_t capacity, UErrorCode*)
using DisplayLanguage = int32_t(__cdecl*)(const char*, const char*, wchar_t*, int32_t, int*);
DisplayLanguage icu() {
    static const DisplayLanguage f = []() -> DisplayLanguage {
        for (const wchar_t* dll : {L"icu.dll", L"icuuc.dll"})   // a segunda é a do Windows 10 mais antigo
            if (const HMODULE m = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
                if (const auto p = GetProcAddress(m, "uloc_getDisplayName")) return reinterpret_cast<DisplayLanguage>(reinterpret_cast<void*>(p));
        return nullptr;
    }();
    return f;
}

// Os códigos do TinyASR que não são os do Windows.
struct Variant { std::string code; const char* detail = nullptr; };   // detail: chave do que vai entre parênteses
Variant known(const std::string& c) {
    if (c == "sr_latn") return {"sr-Latn"};
    if (c == "no-Nynorsk") return {"nn"};
    if (c == "ar-Levantine") return {"ar", "tiny.levant"};
    if (c == "ar-Gulf") return {"ar", "tiny.gulf"};
    if (c == "ku-Kurmanji") return {"ku", "tiny.kurmanji"};
    if (c == "ku-Sorani") return {"ku", "tiny.sorani"};
    return {c};
}

std::wstring appLocale() { return wide(code(language())); }

} // namespace

std::string nativeLanguageName(const std::string& c) {
    wchar_t name[128]{};
    if (GetLocaleInfoEx(wide(known(c).code).c_str(), LOCALE_SNATIVELANGUAGENAME, name, 128) > 1) return utf8(name);
    return c;
}

std::string languageName(const std::string& c) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::string> cache;
    const std::string key = std::string(code(language())) + ' ' + c;
    std::lock_guard lock(mutex);
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    const Variant v = known(c);
    std::string out;
    if (const auto display = icu()) {
        wchar_t name[128]{};
        int error = 0;   // até 0 é sucesso; a ICU devolve o próprio código quando não conhece o idioma
        const int32_t n = display(v.code.c_str(), code(language()), name, 127, &error);
        if (error <= 0 && n > 0 && n < 127) out = utf8(name);
    }
    if (out.empty() || out == v.code) out = nativeLanguageName(c);
    if (v.detail) out += language() == Lang::Zh ? std::string("（") + tr(v.detail) + "）" : std::string(" (") + tr(v.detail) + ")";
    return cache[key] = out;
}

std::string capitalized(const std::string& s) {
    std::wstring w = wide(s);
    if (w.empty()) return s;
    wchar_t up[4]{};
    if (LCMapStringEx(appLocale().c_str(), LCMAP_UPPERCASE | LCMAP_LINGUISTIC_CASING, w.data(), 1, up, 3, nullptr, nullptr, 0) == 1) w[0] = up[0];
    return utf8(w.c_str());
}

std::string languageTitle(const std::string& c) { return capitalized(languageName(c)); }

bool languageMatches(const std::string& c, const std::string& search) {
    const auto first = search.find_first_not_of(' ');
    if (first == std::string::npos) return true;
    const std::wstring needle = wide(search.substr(first, search.find_last_not_of(' ') - first + 1));
    const auto in = [&](const std::string& text) {
        const std::wstring hay = wide(text);
        return FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | LINGUISTIC_IGNORECASE | LINGUISTIC_IGNOREDIACRITIC, hay.data(), static_cast<int>(hay.size()),
                               needle.data(), static_cast<int>(needle.size()), nullptr, nullptr, nullptr, 0) >= 0;
    };
    return search == c || in(languageName(c)) || in(nativeLanguageName(c));
}

void sortByName(std::vector<std::string>& codes) {
    std::vector<std::pair<std::wstring, std::string>> rows;
    for (const auto& c : codes) rows.emplace_back(wide(languageName(c)), c);
    const std::wstring locale = appLocale();
    std::sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
        return CompareStringEx(locale.c_str(), LINGUISTIC_IGNORECASE, a.first.c_str(), -1, b.first.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    for (std::size_t i = 0; i < codes.size(); ++i) codes[i] = std::move(rows[i].second);
}

} // namespace dfiptv::i18n
