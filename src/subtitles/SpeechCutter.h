#pragma once
// Para os modelos de fala que só transcrevem um trecho pronto (Qwen3-ASR): decide quando mandar o
// trecho, onde a frase termina, e lê a resposta. Só contas; quem transcreve é outro
// (helper/ChunkSpeech.h).
//
// A frase atual vai de novo inteira a cada passo. As últimas palavras da resposta ainda podem mudar
// e não aparecem (Rules::hold); as mais antigas voltam ao modelo como começo da resposta seguinte,
// menos as últimas, que ele escreve de novo (Rules::doubt).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dfiptv::subtitles {

class SpeechCutter {
public:
    static constexpr int kRate = 16000, kFrame = kRate / 50;   // 20 ms
    struct Limits {
        int stepMs = 1000;       // de quanto em quanto transcrever a frase que está sendo dita
        int firstMs = 1000;      // o menor trecho que vale a pena mandar
        int pauseMs = 500;       // silêncio que fecha a frase
        int breathMs = 160;      // silêncio curto: a frase segue, mas nenhuma palavra está pela metade
        int longestMs = 11000;   // sem pausa, corta no instante mais baixo do som ainda não mandado
    };
    struct Piece {
        size_t begin = 0, end = 0;   // amostras de audio()
        bool   final = false;
        bool   breath = false;       // termina num silêncio curto
    };

    SpeechCutter() = default;
    explicit SpeechCutter(Limits l) : m_l(l) {}

    // `loose`: o mesmo som sem o limitador, quando ele foi tratado (CaptureFilter.h); é nele que se
    // procuram as pausas.
    void push(const float* samples, size_t n, const float* loose = nullptr) {
        m_audio.insert(m_audio.end(), samples, samples + n);
        m_heard.insert(m_heard.end(), loose ? loose : samples, (loose ? loose : samples) + n);
        m_treated = loose != nullptr;
        while ((m_level.size() + 1) * kFrame <= m_audio.size()) {
            double sum = 0;
            for (size_t i = m_level.size() * kFrame, e = i + kFrame; i < e; ++i) sum += double(m_heard[i]) * m_heard[i];
            hear(float(std::sqrt(sum / kFrame)));
        }
    }
    // O que transcrever agora. Depois de um `final`, chame done() com ele.
    bool next(Piece& out) {
        if (!m_speaking) {   // guarda só um instante antes da fala, para não perder a primeira sílaba
            const size_t keep = size_t(kRate) * 3 / 10;
            if (m_audio.size() > keep + kFrame) drop((m_audio.size() - keep) / kFrame * kFrame);
            return false;
        }
        const size_t length = m_audio.size();
        if (m_quiet * 20 >= m_l.pauseMs) { out = {0, length, true}; return true; }
        // Nunca antes do que já foi mandado: aquelas palavras já estão na tela, e sairiam de novo.
        if (ms(length) >= m_l.longestMs && ms(length - std::min(length, m_sent)) >= std::min(m_l.stepMs, 1500)) { out = {0, quietest(), true}; return true; }
        const int fresh = ms(length - std::min(length, m_sent));
        const bool breath = m_quiet * 20 >= m_l.breathMs && m_freshLoud >= 10;
        if (ms(length) < m_l.firstMs || (fresh < m_l.stepMs && !breath)) return false;
        m_sent = length;
        m_freshLoud = 0;
        out = {0, length, false, breath};
        return true;
    }
    void done(const Piece& p) {
        const bool pause = m_quiet * 20 >= m_l.pauseMs;
        drop(p.end);
        m_sent = 0;
        m_freshLoud = 0;
        if (pause) { m_speaking = false; m_quiet = 0; m_loud = 0; }
    }
    // A placa atrasou: o próximo passo espera juntar mais som, em vez de fazer fila.
    void setStep(int stepMs) { m_l.stepMs = stepMs; }

    const std::vector<float>& audio() const { return m_audio; }
    int64_t start() const { return m_start; }   // amostras desde o começo do fluxo até audio()[0]
    bool    speaking() const { return m_speaking; }

private:
    static int ms(size_t samples) { return int(samples * 1000 / kRate); }

    void hear(float level) {
        m_level.push_back(level);
        // O chão acompanha o que há de mais baixo: desce na hora e sobe devagar (dobra em uns 7 s).
        m_floor = m_floor < 0 ? std::min(level, .01f) : level < m_floor ? level : std::max(m_floor, 1e-5f) * 1.002f;
        // Com o volume aumentado, um chiado que vem depois do silêncio passaria por fala até o chão subir.
        // O mais baixo dos últimos 2,5 a 5 s já é chão: na fala, há sempre um instante baixo.
        m_low = std::min(m_low, level);
        if (m_treated) m_floor = std::max(m_floor, std::min(m_low, m_lowBefore));
        if (++m_lowFrames == 125) { m_lowBefore = m_low; m_low = 1e9f; m_lowFrames = 0; }
        const bool loud = level > std::max(m_floor * 3.f, .0025f);
        m_quiet = loud ? 0 : m_quiet + 1;
        m_freshLoud += loud;
        m_loud = loud ? m_loud + 1 : std::max(0, m_loud - 1);
        if (m_loud >= 5) m_speaking = true;   // 100 ms: um estalo não é fala
    }
    // O instante mais baixo do som novo: corta entre palavras.
    size_t quietest() const {
        const size_t frames = m_level.size(), from = m_sent / kFrame, width = 5;
        size_t best = frames;
        double low = 1e9;
        for (size_t i = from; i + width < frames; ++i) {
            double sum = 0;
            for (size_t k = 0; k < width; ++k) sum += m_level[i + k];
            if (sum < low) { low = sum; best = i + width / 2; }
        }
        return best * kFrame;
    }
    void drop(size_t samples) {
        samples = std::min(samples, m_audio.size());
        m_audio.erase(m_audio.begin(), m_audio.begin() + ptrdiff_t(samples));
        m_heard.erase(m_heard.begin(), m_heard.begin() + ptrdiff_t(samples));
        m_level.erase(m_level.begin(), m_level.begin() + ptrdiff_t(std::min(samples / kFrame, m_level.size())));
        m_start += int64_t(samples);
    }

    Limits             m_l;
    std::vector<float> m_audio, m_heard, m_level;   // m_heard: igual a m_audio, ou sem o limitador
    int64_t            m_start = 0;
    size_t             m_sent = 0;
    float              m_floor = -1, m_low = 1e9f, m_lowBefore = 0;
    int                m_lowFrames = 0;
    int                m_quiet = 0, m_loud = 0, m_freshLoud = 0;   // em quadros; o último, desde o que foi mandado
    bool               m_speaking = false, m_treated = false;
};

// "language Portuguese<asr_text>Boa noite" -> idioma e texto. Sem a marca, é tudo texto.
struct AsrAnswer {
    std::string language, text;
    static AsrAnswer read(std::string_view s) {
        AsrAnswer a;
        constexpr std::string_view mark = "<asr_text>", word = "language ";
        if (const size_t at = s.find(mark); at != s.npos) {
            std::string_view head = s.substr(0, at);
            if (const size_t l = head.find(word); l != head.npos) head.remove_prefix(l + word.size());
            head = head.substr(0, head.find_first_of(",\n"));   // às vezes mais de um: vale o primeiro
            if (head != "None") a.language = head;
            s.remove_prefix(at + mark.size());
        }
        const size_t b = s.find_first_not_of(" \n\r\t");
        if (b != s.npos) a.text = s.substr(b, s.find_last_not_of(" \n\r\t") + 1 - b);
        return a;
    }
};

} // namespace dfiptv::subtitles
