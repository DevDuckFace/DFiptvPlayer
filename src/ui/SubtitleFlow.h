#pragma once
// Legenda corrida: duas linhas que enchem até o fim, uma depois da outra.
// O que já foi escrito não troca de linha: com as duas cheias, a de baixo sobe uma vez e a
// próxima começa embaixo. Só lógica: sem ImGui e sem relógio próprio. Horas em segundos.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace dfiptv::ui {

class SubtitleFlow {
public:
    // Onde uma linha pode acabar (`to`) e a seguinte começar (`next`); `good` = não parte palavra.
    struct Break { std::size_t to, next; bool good; };
    struct Text {
        std::function<float(const std::string&)> width;
        std::function<std::vector<Break>(const std::string&, std::size_t from)> breaks;
    };

    void clear() { m_lines.clear(); m_queue.clear(); m_quiet = false; }

    // A fala `phrase` agora é `text`: cresceu, foi corrigida ou é nova.
    void speech(std::uint64_t phrase, const std::string& text) {
        m_quiet = false;
        if (m_queue.empty() || m_queue.back().id != phrase) m_queue.push_back({phrase});
        m_queue.back().raw = text;
        m_queue.back().join();
    }
    void silence(double now) {
        if (!m_quiet) m_quietAt = now;
        m_quiet = true;
    }

    void step(double now, float maxW, const Text& t) {
        if (m_stale || (maxW != m_maxW && m_maxW > 0.0f)) refill();
        m_stale = false;
        m_maxW = maxW;
        while (!m_queue.empty()) {
            if (!place(m_queue.front(), now, t)) return;   // espera a hora de subir
            if (m_queue.size() == 1) break;
            m_queue.pop_front();
            for (Line& l : m_lines) l.from = kNone;
        }
        // Acabou a fala: fica o tempo de ler e some.
        if (m_quiet && !m_lines.empty() && now >= std::max(m_quietAt + 1.2, m_lines.back().grownAt + readTime(m_lines.back().text))) clear();
    }

    void relayout() { m_stale = true; }   // as letras mudaram de largura: arruma de novo o que está na tela

    struct Line {
        std::string text;
        std::size_t lead = 0, from = kNone;   // text[lead..] é a fala atual a partir do byte `from`
        double      bornAt = 0.0, grownAt = 0.0;
    };
    const std::deque<Line>& lines() const { return m_lines; }
    int  scrolls() const { return m_scrolls; }   // quantas vezes a linha de baixo subiu
    bool empty() const { return m_lines.empty(); }

private:
    static constexpr std::size_t kNone = ~std::size_t{0};
    struct Phrase {
        std::uint64_t id = 0;
        std::string   raw, text;          // como veio, e como entra nas linhas
        std::size_t   placed = 0;         // bytes de `text` já nas linhas
        bool          begun = false;
        std::string   prefix;             // depois de mudar a largura: o que vinha antes na tela...
        std::size_t   skip = 0;           // ...e o que da fala já tinha saído dela
        void join() { text = prefix + raw.substr(std::min(skip, raw.size())); }
    };

    static int columns(const std::string& s) {
        int n = 0;
        for (const char ch : s) { const auto c = static_cast<unsigned char>(ch); n += (c & 0xC0) == 0x80 ? 0 : c >= 0xE3 ? 2 : 1; }
        return n;
    }
    static double readTime(const std::string& s) { return std::clamp(columns(s) * 0.05, 1.5, 3.5); }
    static bool endsWith(const std::string& s, const char* mark) {
        const std::string m = mark;
        return s.size() >= m.size() && s.compare(s.size() - m.size(), m.size(), m) == 0;
    }
    static bool sentenceEnd(const std::string& s) {
        for (const char* m : {".", "!", "?", "…", "。", "！", "？"}) if (endsWith(s, m)) return true;
        return false;
    }
    static bool wide(const std::string& s, std::size_t at) { return at < s.size() && static_cast<unsigned char>(s[at]) >= 0xE3; }
    static bool wideEnd(const std::string& s) { return s.size() >= 3 && wide(s, s.size() - 3); }

    // Outra largura: o que está na tela se arruma de novo, como se fosse dito agora.
    void refill() {
        if (m_lines.empty()) return;
        if (m_queue.empty()) m_queue.emplace_back();
        Phrase& p = m_queue.front();
        std::string before;
        std::size_t from = p.text.size();   // começo do que da fala atual está na tela
        for (const Line& l : m_lines) {
            if (l.from != kNone) { from = l.from; before += (before.empty() || !l.lead || wideEnd(before) ? "" : " ") + l.text.substr(0, l.lead); break; }
            before += (before.empty() || wideEnd(before) ? "" : " ") + l.text;
        }
        if (!before.empty() && before.back() != ' ' && !wideEnd(before)) before += ' ';
        if (from >= p.prefix.size()) { p.skip += from - p.prefix.size(); p.prefix = before; }
        else p.prefix = before + p.prefix.substr(from);
        p.placed = 0;
        p.join();
        m_lines.clear();
    }

    // Tira das linhas o que a correção mudou; o começo igual fica onde está.
    void rewind(Phrase& p) {
        for (std::size_t i = 0; i < m_lines.size(); ++i) {
            Line& l = m_lines[i];
            if (l.from == kNone) continue;
            const std::size_t n = l.text.size() - l.lead;
            std::size_t same = 0;
            while (same < n && l.from + same < p.text.size() && l.text[l.lead + same] == p.text[l.from + same]) ++same;
            if (same == n) continue;
            while (same > 0 && (l.text[l.lead + same] & 0xC0) == 0x80) --same;             // letra inteira
            if (!wide(l.text, l.lead + same))
                while (same > 0 && l.text[l.lead + same - 1] != ' ') --same;               // palavra inteira
            p.placed = std::min(l.from + same, p.text.size());
            l.text.resize(l.lead + same);
            while (!l.text.empty() && l.text.back() == ' ') l.text.pop_back();
            if (l.text.size() <= l.lead) { l.from = kNone; l.lead = 0; }
            m_lines.resize(l.text.empty() ? i : i + 1);
            return;
        }
    }

    // Coloca o que falta da fala. false = precisa subir a linha, e ainda não é hora.
    bool place(Phrase& p, double now, const Text& t) {
        if (p.begun) rewind(p);
        for (;;) {
            while (p.placed < p.text.size() && p.text[p.placed] == ' ') ++p.placed;
            const bool gap = !p.begun || (p.placed > 0 && p.text[p.placed - 1] == ' ');
            if (p.placed >= p.text.size()) { m_waiting = false; return true; }
            bool room = !m_lines.empty();
            if (room && !p.begun && sentenceEnd(m_lines.back().text) && t.width(m_lines.back().text) >= m_maxW * 0.5f) room = false;
            if (room && append(p, gap, now, t)) { if (p.placed >= p.text.size()) { m_waiting = false; return true; } continue; }
            if (m_lines.size() >= 2) {
                // Subir não pode atropelar a leitura; nem esperar tanto que a legenda atrase.
                if (!m_waiting) { m_waiting = true; m_waitedAt = now; }
                const Line &top = m_lines.front(), &low = m_lines.back();
                const double ready = std::max(top.grownAt + std::min(1.5, readTime(top.text)), low.bornAt + 1.0);
                if (now < ready && now < m_waitedAt + 1.2) return false;
                m_lines.pop_front();
                ++m_scrolls;
            }
            m_waiting = false;
            m_lines.push_back({});
            m_lines.back().bornAt = m_lines.back().grownAt = now;
            append(p, false, now, t);
        }
    }

    // Quanto couber na última linha. false = nem uma palavra coube.
    bool append(Phrase& p, bool gap, double now, const Text& t) {
        Line& l = m_lines.back();
        const bool space = gap && !l.text.empty() && !(wideEnd(l.text) && wide(p.text, p.placed));
        const std::string head = l.text + (space ? " " : "");
        const auto fits = [&](std::size_t to) { return t.width(head + p.text.substr(p.placed, to - p.placed)) <= m_maxW; };
        std::size_t to = 0, next = 0;
        if (fits(p.text.size())) to = next = p.text.size();
        else {
            std::size_t rough = 0, roughNext = 0;
            for (const Break& b : t.breaks(p.text, p.placed)) {
                if (b.to <= p.placed) continue;
                if (!fits(b.to)) break;
                if (b.good) { to = b.to; next = b.next; } else { rough = b.to; roughNext = b.next; }
            }
            if (!to && l.text.empty()) { to = rough; next = roughNext; }
            if (!to && l.text.empty()) {   // uma palavra maior que a linha: corta entre letras
                to = p.placed;
                for (std::size_t at = to + 1; at <= p.text.size(); ++at) {
                    if (at < p.text.size() && (p.text[at] & 0xC0) == 0x80) continue;
                    if (to > p.placed && !fits(at)) break;
                    to = at;
                }
                next = to;
            }
            if (!to) {   // a palavra cresceu e não cabe mais: vai inteira para a outra linha
                const std::size_t cut = gap || wideEnd(l.text) ? std::string::npos : l.text.rfind(' ');
                if (cut != std::string::npos && l.from != kNone && cut + 1 > l.lead) {
                    p.placed = l.from + cut + 1 - l.lead;
                    l.text.resize(cut);
                }
                return false;
            }
        }
        if (l.from == kNone) { l.lead = head.size(); l.from = p.placed; }
        l.text = head + p.text.substr(p.placed, to - p.placed);
        l.grownAt = now;
        p.placed = next;
        p.begun = true;
        return true;
    }

    std::deque<Line>   m_lines;    // no máximo duas
    std::deque<Phrase> m_queue;    // a primeira é a que está entrando
    float              m_maxW = 0.0f;
    int                m_scrolls = 0;
    bool               m_quiet = false, m_waiting = false, m_stale = false;
    double             m_quietAt = 0.0, m_waitedAt = 0.0;
};

} // namespace dfiptv::ui
