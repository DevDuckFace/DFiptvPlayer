#pragma once
// Que idioma o canal fala. O reconhecimento só informa isso no fim de algumas frases (há canais
// em que nunca informa), então o próprio texto também conta: alfabeto e palavras comuns.
// Só lógica: sem processo e sem Windows.

#include "Phrases.h"

#include <array>
#include <deque>
#include <map>
#include <sstream>
#include <string>
#include <string_view>

namespace dfiptv::subtitles {

// "pt-BR" -> "pt"
inline std::string baseLanguage(std::string_view tag) { return std::string(tag.substr(0, tag.find('-'))); }

// Quanto o texto pesa como prova: palavras, ou metade dos ideogramas.
inline int wordsIn(std::string_view s) {
    int wide = 0, words = 0;
    bool in = false;
    for (size_t i = 0; i < s.size();) {
        const char32_t c = nextChar(s, i);
        const bool w = isWide(c) && !isWidePunct(c);
        const bool letter = !w && c > ' ' && !isWidePunct(c);
        wide += w;
        words += letter && !in;
        in = letter;
    }
    return words + (wide + 1) / 2;
}

// "" = não dá para dizer.
inline std::string guessLanguage(std::string_view text) {
    int latin = 0, cyrillic = 0, han = 0, kana = 0, arabic = 0, other = 0;
    std::string lower;
    for (size_t i = 0; i < text.size();) {
        const size_t at = i;
        char32_t c = nextChar(text, i);
        if (c >= 'A' && c <= 'Z') lower += char(c + 32);
        else if (c >= 0xC0 && c <= 0xDE && c != 0xD7) { lower += '\xC3'; lower += char(c - 0xC0 + 0xA0); }
        else if (c == '\'' || c == 0x2019) lower += "' ";
        else if (c < 0x80 && !(c >= 'a' && c <= 'z')) lower += ' ';
        else lower.append(text.substr(at, i - at));
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c < 0x250)) ++latin;
        else if (c >= 0x400 && c < 0x530) ++cyrillic;
        else if (c >= 0x3040 && c < 0x3100) ++kana;
        else if (c >= 0x3400 && c < 0xA000) ++han;
        else if (c >= 0x600 && c < 0x700) ++arabic;
        else if (c >= 0x370 && !isWidePunct(c) && !(c >= 0x2000 && c < 0x2100)) ++other;
    }
    const int letters = latin + cyrillic + 2 * (han + kana) + arabic + other;
    if (letters < 8) return {};
    if (kana * 10 > han + kana && 4 * (han + kana) > letters) return "ja";
    if (4 * han > letters) return "zh";
    // ucraniano, búlgaro e sérvio também são cirílicos: aí quem decide é o reconhecimento
    if (10 * cyrillic > 6 * letters) return "ru";
    if (10 * arabic > 6 * letters) return "ar";
    if (10 * latin < 9 * letters) return {};

    static constexpr std::array<std::pair<const char*, const char*>, 7> kCommon = {{
        {"pt", " o a os as um uma de do da dos das em no na nos nas que não é e com para por foi mais ao à são está ele ela isso muito você também já mas se pela pelo ter tem seu sua "},
        {"en", " the a an of to and in is that it for on was with as are be this have has from at by they we you not will his her their but which or been were who would there he she i "},
        {"es", " el la los las un una de del en que no es y con para por fue más al son está él ella esto muy usted también ya pero se lo su sus ha han como hay este esta sin "},
        {"fr", " le la les un une des de du en que ne pas est et avec pour par été plus au aux sont il elle ce cette très vous aussi mais se à qui dans sur l' d' qu' c' j' n' s' nous on a ont "},
        {"de", " der die das ein eine einen dem den des von zu und in ist nicht mit für auf war als sind auch es er sie wir ich im am werden wird hat haben sich dass bei nach aber oder wie noch "},
        {"it", " il lo la gli le un una di del della dei delle in nel nella che non è e con per da dal sono più al alla ha ho hanno questo questa anche ma se si l' d' dell' all' un' c' come "},
        {"tr", " bir ve bu da de için ile çok ne var yok daha gibi olan olarak ama değil o ben biz siz sonra kadar en mi mı şimdi her diye oldu ise ki şey "},
    }};
    std::array<int, kCommon.size()> hits{};
    int words = 0;
    std::istringstream in(lower);
    for (std::string w; in >> w;) {
        ++words;
        w = ' ' + w + ' ';
        for (size_t k = 0; k < kCommon.size(); ++k) hits[k] += std::string_view(kCommon[k].second).find(w) != std::string_view::npos;
    }
    size_t top = 0;
    int second = 0;
    for (size_t k = 1; k < hits.size(); ++k) if (hits[k] > hits[top]) top = k;
    for (size_t k = 0; k < hits.size(); ++k) if (k != top) second = std::max(second, hits[k]);
    if (hits[top] < 2 || hits[top] * 6 < words || hits[top] * 3 < second * 4) return {};
    return kCommon[top].first;
}

// Fixa o idioma do canal só depois de fala suficiente e coerente, e só troca quando outro
// idioma toma o lugar dele. Uma frase solta em outro idioma não muda nada.
class LanguageLock {
public:
    // Uma frase fechada. `tag`: o que o reconhecimento informou ("" se nada).
    // true = o idioma fixado mudou.
    bool add(std::string_view text, std::string_view tag) {
        std::string lang = guessLanguage(text);
        const int words = wordsIn(text);
        int weight = words;
        const std::string told = baseLanguage(tag);
        if (lang.empty() || (lang == "ru" && !told.empty() && told != "ru" && isCyrillicOther(told))) {
            // Sem prova no texto, o rótulo vale menos: é o que mais erra em trecho curto.
            lang = told;
            weight = words >= 4 ? (words + 1) / 2 : 0;
        }
        if (lang.empty() || weight < 2) return false;
        m_recent.push_back({lang, weight});
        if (m_recent.size() > 12) m_recent.pop_front();

        // O idioma já fixado zera a conta dos outros: para trocar, é preciso fala seguida.
        if (lang == m_locked) { m_recent.clear(); return false; }
        std::map<std::string, std::pair<int, int>> sum;   // peso, frases
        int total = 0;
        for (const auto& e : m_recent) {
            sum[e.lang].first += e.weight;
            ++sum[e.lang].second;
            total += e.weight;
        }
        const auto [mine, phrases] = sum[lang];
        if (phrases < 2 || mine < (m_locked.empty() ? 12 : 16) || mine * 10 < total * 8) return false;
        m_locked = lang;
        m_recent.clear();
        return true;
    }
    const std::string& locked() const { return m_locked; }   // "" = ainda ouvindo
    void reset() { m_locked.clear(); m_recent.clear(); }

private:
    static bool isCyrillicOther(const std::string& l) { return l == "uk" || l == "bg" || l == "sr" || l == "mk" || l == "be" || l == "kk"; }
    struct Evidence { std::string lang; int weight; };
    std::deque<Evidence> m_recent;
    std::string          m_locked;
};

} // namespace dfiptv::subtitles
