#pragma once
// Transforma as palavras do reconhecimento em frases que cabem na legenda.
// Só lógica: sem processo, sem relógio e sem Windows.

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dfiptv::subtitles {

// Ponto de código em s[i], e avança i. Byte inválido conta como um caractere.
inline char32_t nextChar(std::string_view s, size_t& i) {
    const unsigned char c = static_cast<unsigned char>(s[i++]);
    const int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    char32_t cp = more == 3 ? c & 7u : more == 2 ? c & 15u : more == 1 ? c & 31u : c;
    for (int k = 0; k < more && i < s.size() && (s[i] & 0xC0) == 0x80; ++k) cp = cp << 6 | (s[i++] & 0x3Fu);
    return cp;
}
// Caracteres largos, escritos sem espaço entre palavras (chinês e japonês).
inline bool isWide(char32_t c) {
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFF60) || c >= 0x20000;
}
inline bool isWidePunct(char32_t c) { return (c >= 0x3000 && c <= 0x303F) || (c >= 0xFF00 && c <= 0xFF20); }
inline int columnsOf(std::string_view s) {
    int n = 0;
    for (size_t i = 0; i < s.size();) n += isWide(nextChar(s, i)) ? 2 : 1;
    return n;
}

// O menor pedaço que aparece de uma vez: uma palavra ou um ideograma, com a pontuação junto.
struct Unit {
    std::string text;
    bool        space = false;        // separado do anterior por espaço
    int64_t     start = 0, end = 0;   // ms
};
struct Piece {
    std::vector<Unit> units;
    bool              final = false;  // false: ainda está sendo falada
};

inline std::string textOf(const std::vector<Unit>& units) {
    std::string s;
    for (const auto& u : units) {
        if (u.space && !s.empty()) s += ' ';
        s += u.text;
    }
    return s;
}

inline std::vector<Unit> splitUnits(std::string_view text) {
    std::vector<Unit> out;
    bool space = true;
    for (size_t i = 0; i < text.size();) {
        const size_t at = i;
        const char32_t c = nextChar(text, i);
        if (c <= ' ') { space = true; continue; }
        if (space || out.empty() || (isWide(c) && !isWidePunct(c))) out.push_back({{}, space});
        out.back().text.append(text.substr(at, i - at));
        space = false;
    }
    return out;
}
inline char32_t lastChar(const std::string& s) {
    char32_t c = 0;
    for (size_t i = 0; i < s.size();) c = nextChar(s, i);
    return c;
}
inline bool endsSentence(const Unit& u) {
    const char32_t c = lastChar(u.text);
    return c == '.' || c == '?' || c == '!' || c == 0x2026 || c == 0x3002 || c == 0xFF01 || c == 0xFF1F;
}
inline bool endsClause(const Unit& u) {
    const char32_t c = lastChar(u.text);
    return c == ',' || c == ';' || c == ':' || c == 0xFF0C || c == 0x3001 || c == 0xFF1B || c == 0xFF1A;
}

// O modelo de fala escreve "<unk>" no lugar de um símbolo que não conhece ("61<unk>"). Vem sempre
// inteiro; sai aqui, antes de virar frase, para não chegar à tela nem à tradução.
inline std::string withoutUnknown(std::string_view text) {
    static constexpr std::string_view kMark = "<unk>";
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    std::string out;
    for (size_t at; (at = text.find(kMark)) != std::string_view::npos;) {
        out.append(text.substr(0, at));
        text.remove_prefix(at + kMark.size());
        if (out.empty() || text.empty()) continue;
        if (digit(out.back()) && digit(text.front())) out += ' ';   // dois números não viram um
        if (std::string_view(",.;:?! ").find(text.front()) != std::string_view::npos)
            while (!out.empty() && out.back() == ' ') out.pop_back();
    }
    return out.append(text);
}

class PhraseSplitter {
public:
    explicit PhraseSplitter(int maxColumns) : m_max(maxColumns) {}

    void setMaxColumns(int columns) { m_max = columns; }
    // `skipMs`: ignora o que foi dito até aí (já virou frase antes).
    void reset(int64_t skipMs = INT64_MIN) { m_units.clear(); m_from = m_fresh = 0; m_skip = skipMs; }

    // `text`: tudo o que foi reconhecido desde o último `final`; `nowMs`: até onde o áudio foi
    // processado; `steady`: as palavras novas vêm várias de uma vez, faladas uma atrás da outra (o
    // modelo de trechos fecha a frase sozinho nas pausas). Devolve as frases que acabaram de fechar e, por último, a que ainda está aberta.
    std::vector<Piece> update(std::string_view text, int64_t nowMs, bool final, bool steady = false) {
        // Esse modelo também muda a pontuação do que já escreveu: cortar lá atrás criaria uma frase
        // velha, que chegaria tarde demais para a tela.
        m_fresh = steady ? m_units.size() : 0;
        merge(text, nowMs, steady);
        return pieces(final);
    }
    // O mesmo, com palavras que já trazem a hora e não mudam mais.
    std::vector<Piece> update(const std::vector<Unit>& units, bool final) {
        m_fresh = m_units.size();
        m_units = units;
        m_from = std::min(m_from, m_units.size());
        return pieces(final);
    }

private:
    std::vector<Piece> pieces(bool final) {
        while (m_from < m_units.size() && m_units[m_from].start <= m_skip) ++m_from;
        std::vector<Piece> out;
        while (m_from < m_units.size()) {
            const size_t end = cut();
            const bool closed = end < m_units.size() || final;
            out.push_back({{m_units.begin() + ptrdiff_t(m_from), m_units.begin() + ptrdiff_t(end)}, closed});
            if (!closed) break;
            m_from = end;
        }
        if (final) reset(m_skip);
        return out;
    }

    // O reconhecimento só cresce, e só informa a hora das palavras no fim da frase. Até lá, vale
    // quando cada uma apareceu: medido em cinco idiomas, de 10 a 250 ms depois de começar.
    void merge(std::string_view text, int64_t nowMs, bool steady) {
        std::vector<Unit> now = splitUnits(text);
        const size_t known = std::min(m_units.size(), now.size());
        for (size_t k = 0; k < known; ++k) {
            now[k].start = m_units[k].start;
            now[k].end = now[k].text == m_units[k].text ? m_units[k].end : nowMs;
        }
        const int64_t count = int64_t(now.size() - known);
        const int64_t from = !steady ? nowMs - 250 : known ? std::min(now[known - 1].end, nowMs - 250) : nowMs - 1000;
        const int64_t span = steady ? nowMs - from : 240;
        for (int64_t k = 0; k < count; ++k) {
            now[known + size_t(k)].start = from + span * k / count;
            now[known + size_t(k)].end = from + span * (k + 1) / count;
        }
        m_units = std::move(now);
        m_from = std::min(m_from, m_units.size());
    }

    // Onde termina a frase que começa em m_from; m_units.size() = ainda não terminou.
    // Corta assim que há um bom lugar: voltar atrás repetiria na frase seguinte o que já apareceu.
    size_t cut() const {
        int columns = 0;
        for (size_t i = m_from; i < m_units.size(); ++i) {
            const Unit& u = m_units[i];
            columns += columnsOf(u.text) + (u.space && i > m_from ? 1 : 0);
            if (columns > m_max && i > m_from) return i;
            if (i + 1 == m_units.size()) break;
            if (i + 1 < m_fresh) continue;
            const int64_t pause = gap(i + 1);
            if (columns >= 12 && endsSentence(u)) return i + 1;
            if (columns >= 20 && pause >= 700) return i + 1;
            if (columns * 2 >= m_max && (endsClause(u) || pause >= 300)) return i + 1;
        }
        return m_units.size();
    }
    int64_t gap(size_t i) const { return m_units[i].start - m_units[i - 1].end; }   // silêncio antes de i

    int               m_max;
    std::vector<Unit> m_units;
    size_t            m_from = 0, m_fresh = 0;   // m_fresh: a primeira palavra que ainda não tinha vindo
    int64_t           m_skip = INT64_MIN;
};

} // namespace dfiptv::subtitles
