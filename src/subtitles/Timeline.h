#pragma once
// Decide o que mostrar em cada instante: nunca antes de a fala ser ouvida, com tempo de ler, e
// sem acumular atraso. O texto que chega adiantado espera a hora; o que chega atrasado entra já.
// Só lógica: sem processo, sem relógio próprio e sem Windows. Horas em µs.

#include "SubtitleService.h"

#include <algorithm>
#include <deque>

namespace dfiptv::subtitles {

struct PhraseUpdate {
    struct Mark { uint32_t end = 0; int64_t pts = 0; };   // text[0..end) pode aparecer a partir de pts
    unsigned          source = 0;
    uint64_t          phrase = 0;       // cresce a cada frase
    bool              final = false;
    bool              translated = false;
    uint32_t          stable = 0;
    std::string       language, target; // falado; de destino
    std::string       text;
    std::vector<Mark> marks;            // em ordem; a última cobre o texto todo
};

class Timeline {
public:
    void clear() { m_items.clear(); m_shownAt = -1; m_gone = 0; }

    void add(PhraseUpdate u) {
        if (u.phrase <= m_gone || u.text.empty() || u.marks.empty()) return;
        auto it = std::find_if(m_items.begin(), m_items.end(), [&](const Item& i) { return i.phrase >= u.phrase; });
        if (it == m_items.end() || it->phrase != u.phrase) it = m_items.insert(it, Item{u.phrase, {}, -1});
        // Na transcrição, a versão nova contém a antiga. Na tradução, a antiga vale até a hora da nova.
        if (!u.translated) it->updates.clear();
        it->updates.push_back(std::move(u));
        if (it->updates.size() > 8) it->updates.pop_front();
    }

    // `text` vazio = nada a mostrar. Não preenche `source` nem `revision`.
    Caption at(int64_t now) {
        while (m_items.size() > 1) {
            for (auto& i : m_items) if (i.seenAt < 0 && visible(i, now).bytes) i.seenAt = now;
            const Item& next = m_items[1];
            if (next.seenAt < 0) break;
            const View v = visible(m_items[0], now);
            const bool shown = m_shownAt >= 0;
            const bool read = shown && now >= m_shownAt + readTime(v, 45, 800, 2500);
            const bool late = now - next.seenAt >= kMaxWait || (m_items.size() > 2 && m_items[2].seenAt >= 0);
            if (v.bytes && !read && !late) break;
            drop();
        }
        Caption c;
        if (m_items.empty()) return c;
        const View v = visible(m_items[0], now);
        if (!v.bytes) return c;
        const PhraseUpdate& u = *v.update;
        if (m_shownAt < 0) { m_shownAt = m_grownAt = now; m_bytes = v.bytes; }
        if (v.bytes != m_bytes) { m_bytes = v.bytes; m_grownAt = now; }
        const bool whole = v.bytes == u.text.size();
        if (u.final && whole) {
            if (now >= std::max(m_grownAt + 1'200'000, m_shownAt + readTime(v, 60, 1500, 5000))) { drop(); return c; }
        } else if (now - m_grownAt >= 6'000'000) {
            return c;   // a fala parou no meio; se continuar, o texto volta
        }
        c.text = u.text.substr(0, v.bytes);
        c.stableBytes = std::min<size_t>(u.stable, v.bytes);
        c.final = u.final && whole;
        c.translated = u.translated;
        c.spokenLanguage = u.language;
        c.phrase = u.phrase;
        return c;
    }

private:
    static constexpr int64_t kMaxWait = 900'000;   // o quanto uma frase pronta espera a anterior ser lida

    struct Item { uint64_t phrase; std::deque<PhraseUpdate> updates; int64_t seenAt; };
    struct View { const PhraseUpdate* update = nullptr; size_t bytes = 0; };

    static View visible(const Item& item, int64_t now) {
        // A mais nova, a não ser que uma anterior já mostre mais: o texto não encolhe na tela.
        View best;
        for (auto u = item.updates.rbegin(); u != item.updates.rend(); ++u) {
            size_t bytes = 0;
            for (const auto& m : u->marks) if (m.pts <= now) bytes = std::min<size_t>(m.end, u->text.size());
            if (bytes > best.bytes) best = {&*u, bytes};
            if (bytes == u->text.size()) break;
        }
        return best;
    }
    static int64_t readTime(const View& v, int perColumnMs, int minMs, int maxMs) {
        int columns = 0;
        if (v.update)
            for (size_t i = 0; i < v.bytes; ++i) {
                const auto c = static_cast<unsigned char>(v.update->text[i]);
                columns += (c & 0xC0) == 0x80 ? 0 : c >= 0xE3 ? 2 : 1;
            }
        return int64_t(std::clamp(columns * perColumnMs, minMs, maxMs)) * 1000;
    }
    void drop() { m_gone = m_items.front().phrase; m_items.pop_front(); m_shownAt = -1; }

    std::deque<Item> m_items;          // a primeira é a que está na tela
    uint64_t         m_gone = 0;
    int64_t          m_shownAt = -1, m_grownAt = 0;
    size_t           m_bytes = 0;
};

} // namespace dfiptv::subtitles
