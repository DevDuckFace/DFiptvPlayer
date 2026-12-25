#include "core/I18n.h"

#include <windows.h>

#include <algorithm>

#include <array>
#include <atomic>
#include <cstdlib>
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

} // namespace dfiptv::i18n
