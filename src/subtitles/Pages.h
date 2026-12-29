#pragma once
// Da tradução de uma frase às páginas da legenda. Enquanto a frase ainda está sendo falada, só
// mostra o começo em que duas traduções seguidas concordam: o fim muda a cada palavra ouvida.
// Só lógica: sem processo e sem Windows.

#include "Phrases.h"
#include "Timeline.h"

#include <map>

namespace dfiptv::subtitles {

inline constexpr uint64_t kPagesPerPhrase = 8;   // os números das páginas de uma frase são seguidos

struct SourcePhrase {
    unsigned             source = 0;
    uint64_t             phrase = 0;
    bool                 final = false;
    std::string          language, target, text;
    std::vector<int64_t> pts;       // quando se ouve cada palavra
};

class Pages {
public:
    // O que já se mostrou da frase: a próxima tradução continua daqui, sem reescrever o que foi lido.
    std::string shown(uint64_t phrase) const {
        const auto it = m_last.find(phrase);
        return it == m_last.end() ? "" : textOf({it->second.units.begin(), it->second.units.begin() + ptrdiff_t(it->second.shown)});
    }

    std::vector<PhraseUpdate> add(const SourcePhrase& s, std::string_view translation) {
        while (!m_last.empty() && m_last.begin()->first < s.phrase) m_last.erase(m_last.begin());
        std::vector<Unit> units = splitUnits(translation);
        Known& known = m_last[s.phrase];
        size_t agreed = 0;
        while (agreed < units.size() && agreed < known.units.size() && same(units[agreed].text, known.units[agreed].text)) ++agreed;
        // O que aparece não volta atrás, então não se decide cedo: com pouca fala ouvida a tradução
        // erra o sentido, e a última palavra é a que mais muda (gênero, plural).
        const size_t show = s.final ? units.size() : s.pts.size() < 4 ? 0 : agreed ? agreed - 1 : 0;

        // Cada palavra entra na altura da fala em que está; a que já tinha hora fica com ela.
        std::vector<int64_t> pts(units.size());
        for (size_t i = 0; i < units.size() && !s.pts.empty(); ++i) {
            pts[i] = i < agreed ? known.pts[i] : s.pts[std::min(s.pts.size() - 1, i * s.pts.size() / units.size())];
            if (i) pts[i] = std::max(pts[i], pts[i - 1]);
        }
        if (!s.final) {
            // O que já apareceu não encolhe nem troca maiúscula: espera a tradução nova chegar lá.
            for (size_t i = 0; i < std::min(agreed, known.shown); ++i) units[i].text = known.units[i].text;
            if (show < known.shown) return {};
        }
        known.units = units;
        known.pts = pts;
        known.shown = show;

        std::vector<PhraseUpdate> out;
        size_t page = 0;
        for (size_t from = 0; from < show && page < kPagesPerPhrase; ++page) {
            const size_t end = pageEnd(units, from, show);
            PhraseUpdate u;
            u.source = s.source;
            u.phrase = s.phrase * kPagesPerPhrase + page;
            u.translated = true;
            u.final = s.final || end < show;
            u.language = s.language;
            u.target = s.target;
            for (size_t i = from; i < end; ++i) {
                if (units[i].space && i > from) u.text += ' ';
                u.text += units[i].text;
                u.marks.push_back({uint32_t(u.text.size()), pts[i]});
            }
            u.stable = uint32_t(u.text.size());
            from = end;
            // Uma página pronta não vai de novo enquanto a frase cresce: chegaria como fala atrasada.
            if (known.sent.size() <= page) known.sent.resize(page + 1);
            if (known.sent[page] == std::pair(u.text, u.final)) continue;
            known.sent[page] = {u.text, u.final};
            out.push_back(std::move(u));
        }
        return out;
    }

private:
    struct Known { std::vector<Unit> units; std::vector<int64_t> pts; size_t shown = 0; std::vector<std::pair<std::string, bool>> sent; };   // sent: o que já foi de cada página

    static bool same(std::string_view a, std::string_view b) {   // sem ligar para maiúscula e vírgula
        auto trim = [](std::string_view s) {
            while (s.size() > 1 && std::string_view(",.;:").find(s.back()) != std::string_view::npos) s.remove_suffix(1);
            return s;
        };
        auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
        a = trim(a);
        b = trim(b);
        return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return lower(x) == lower(y); });
    }

    static size_t pageEnd(const std::vector<Unit>& units, size_t from, size_t to) {
        int columns = 0;
        for (size_t i = from; i < to; ++i) {
            columns += columnsOf(units[i].text) + (units[i].space && i > from ? 1 : 0);
            if (columns > kMaxCaptionColumns && i > from) return i;
            if (i + 1 < to && columns * 2 >= kMaxCaptionColumns && (endsClause(units[i]) || endsSentence(units[i]))) return i + 1;
        }
        return to;
    }

    std::map<uint64_t, Known> m_last;
};

} // namespace dfiptv::subtitles
