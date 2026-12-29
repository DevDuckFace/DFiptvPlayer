#pragma once
// O que o TinyASR ouve, em texto que só cresce. Ele escreve depressa e volta atrás: a cada releitura
// muda a hora e às vezes a própria palavra, quase sempre nas duas últimas. Aqui, o que já apareceu
// não muda mais, e as últimas esperam. Só lógica: sem processo e sem Windows.

#include "Phrases.h"
#include "TinyPacks.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dfiptv::subtitles {

struct TinyEvent {
    std::vector<Unit> sure, open;   // confirmadas agora; ainda em aberto (só uma das duas)
};

class TinyText {
public:
    // Medido em seis idiomas: segurando duas palavras, 3,8% saem diferentes da versão final do modelo;
    // uma, 6,2%; e com o rascunho mais novo dele ("tail") seria o dobro.
    static constexpr size_t kHold = 2;

    // O que ele disse nesta vez, em ordem. true = `units()` mudou ou a frase fechou.
    bool add(const std::vector<TinyEvent>& events) {
        bool changed = false;
        if (m_final) { m_units.clear(); m_final = false; }
        for (const auto& e : events) {
            auto open = e.open;
            open.resize(open.size() - std::min(open.size(), kHold));
            m_sure.insert(m_sure.end(), e.sure.begin(), e.sure.end());
            changed |= grow(m_sure);
            changed |= grow(open);
            // Tudo o que apareceu já está confirmado: a frase pode fechar.
            if (!e.sure.empty() && !m_units.empty() && m_units.back().start <= m_sure.back().end) m_final = changed = true;
        }
        if (m_final) m_sure.clear();
        return changed;
    }
    const std::vector<Unit>& units() const { return m_units; }   // desde a última frase fechada
    bool final() const { return m_final; }
    void reset() { *this = {}; }

private:
    static std::string plain(const std::string& s) {   // sem ligar para maiúscula e pontuação
        std::string out;
        for (const char c : s) if (std::string_view(".,?!:;").find(c) == std::string_view::npos) out += c >= 'A' && c <= 'Z' ? char(c + 32) : c;
        return out;
    }
    // Acrescenta o que vem depois da última palavra mostrada, esteja ela onde estiver na versão nova.
    bool grow(const std::vector<Unit>& now) {
        size_t next = 0;
        if (m_last.start >= 0) {
            int64_t best = 600;
            bool found = false;
            for (size_t i = 0; i < now.size(); ++i) {
                const int64_t away = std::abs(now[i].start - m_last.start) - (plain(now[i].text) == plain(m_last.text) ? 300 : 0);
                if (away < best) { best = away; next = i + 1; found = true; }
            }
            if (!found) while (next < now.size() && now[next].start <= m_last.start + 100) ++next;
        }
        const bool any = next < now.size();
        for (; next < now.size(); ++next) {
            m_units.push_back(now[next]);
            m_last = now[next];
        }
        return any;
    }

    std::vector<Unit> m_units, m_sure;
    Unit              m_last{{}, false, -1, -1};
    bool              m_final = false;
};

// Do código do detector para o do pacote: "zh" -> "zh-Hans". "" = nenhum pacote o entende.
inline std::string tinyCode(const std::string& heard) {
    if (heard == "nn") return "no-Nynorsk";
    const std::string base = heard.substr(0, heard.find('-'));
    std::string closest;
    for (const auto& f : tinyPacks())
        for (const auto& l : f.languages) {
            if (l == heard) return l;
            if (closest.empty() && l.substr(0, l.find_first_of("-_")) == base) closest = l;
        }
    return closest;
}
inline std::string tinyPackOf(const std::string& language) {
    for (const auto& f : tinyPacks()) for (const auto& l : f.languages) if (l == language) return f.id;
    return {};
}

// Que idioma o canal fala, pelo detector. Na dúvida, espera mais fala em vez de chutar. Medido com
// gravações de 9 idiomas, começando em quatro pontos: uma resposta boa sozinha errava 4 vezes em 72
// (tradução por cima da voz original, dois segundos de fala); duas seguidas, nenhuma em 64.
class TinyLanguage {
public:
    struct Guess { std::string language; float p = 0; };

    // Uma resposta, da mais provável para a menos; `speechMs`: quanta fala havia no trecho.
    // true = `language()` mudou.
    bool add(int speechMs, const std::vector<Guess>& top) {
        if (!m_language.empty() && speechMs < 3000) return false;   // pouca fala não confirma nem desmente
        const std::string best = top.empty() || silent(top[0].language) ? "" : top[0].language;
        const float p = best.empty() ? 0 : top[0].p;
        const bool sure = m_language.empty() ? speechMs >= 1000 && p >= (speechMs >= 5000 ? .6f : speechMs >= 2000 ? .75f : .85f)   // os limites do autor
                                             : p >= .8f && best != m_language;
        if (std::exchange(m_rival, sure ? best : "") != best || !sure) return false;
        return decide(best);
    }
    // Um trecho curto que não se repete, enquanto não há certeza. Fala com sotaque vira "other" nos
    // trechos longos, mas nos curtos o idioma certo lidera quase sempre: a soma deles decide.
    bool vote(int speechMs, const std::vector<Guess>& top) {
        if (!m_language.empty() || speechMs < 2500) return false;
        float known = 1;
        for (const auto& g : top) if (silent(g.language)) known -= g.p;
        m_votes.emplace_back();
        for (const auto& g : top) if (!silent(g.language)) m_votes.back().push_back({g.language, g.p / std::max(.2f, known)});
        if (m_votes.size() > 6) m_votes.erase(m_votes.begin());
        std::vector<Guess> sum;
        for (const auto& v : m_votes)
            for (const auto& g : v) {
                const auto it = std::find_if(sum.begin(), sum.end(), [&](const Guess& s) { return s.language == g.language; });
                if (it == sum.end()) sum.push_back(g); else it->p += g.p;
            }
        std::sort(sum.begin(), sum.end(), [](const Guess& a, const Guess& b) { return a.p > b.p; });
        if (m_votes.size() < 2 || sum.empty() || sum[0].p < 1 || (sum.size() > 1 && sum[0].p < 2.5f * sum[1].p)) return false;
        return decide(sum[0].language);
    }
    const std::string& language() const { return m_language; }   // código do detector; "" = ainda ouvindo
    bool doubting() const { return !m_rival.empty(); }           // apareceu uma vez: vale conferir logo
    void reset() { *this = {}; }

private:
    static bool silent(const std::string& l) { return l == "other" || l == "nospeech"; }
    bool decide(const std::string& language) {
        m_language = language;
        m_rival.clear();
        m_votes.clear();
        return true;
    }

    std::string                     m_language, m_rival;
    std::vector<std::vector<Guess>> m_votes;
};

} // namespace dfiptv::subtitles
