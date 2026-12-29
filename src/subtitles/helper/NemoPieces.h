#pragma once
// Os modelos do NeMo que só transcrevem trechos prontos (Parakeet TDT, Canary). Não foi
// experimentado com nenhum deles, só compilado: segue o que nemo_speech/asr.h documenta.

#include "../Answer.h"
#include "PieceEar.h"

#include <memory>
#include <vector>

namespace dfiptv::subtitles {

class NemoPieces : public PieceEar {
public:
    explicit NemoPieces(std::unique_ptr<Speech> speech) : m_speech(std::move(speech)) {
        for (const int seconds : {2, 11}) {   // aquece a placa
            const std::vector<float> silence(size_t(seconds) * SpeechCutter::kRate);
            Heard h;
            transcribe(silence.data(), silence.size(), h);
        }
    }
    void setTarget(const std::string& language) override { m_target = language; m_works = -1; }
    bool tellsLanguage() const override { return false; }   // alguns informam, outros não

private:
    void hear(const float* audio, const SpeechCutter::Piece& p, int lengthMs, Heard& out) override {
        transcribe(audio, p.end, out);
        if (p.final || lengthMs < kTrustMs) { if (!p.final) out.text.clear(); return; }
        // Ele não continua de um começo dado, e pode mudar qualquer palavra: só aparece o que saiu
        // igual em duas vezes seguidas.
        const std::string same = agreed(m_last, out.text);
        m_last = out.text;
        if (same.size() > m_shown.size() && same.compare(0, m_shown.size(), m_shown) == 0) m_shown = same;
        out.text = m_shown;
    }
    void forget() override { m_last.clear(); m_shown.clear(); }

    // O Canary exige um idioma, e os outros recusam o que não conhecem: fica o primeiro que ele aceitar.
    void transcribe(const float* audio, size_t n, Heard& out) {
        const std::string tries[] = {"auto", m_target, "en", "en-US", ""};
        for (int i = std::max(0, m_works); i < int(std::size(tries)); ++i) {
            if (i == 1 && tries[i].empty()) continue;
            if (m_speech->recognize(audio, n, tries[i], out, i + 1 == int(std::size(tries)))) { m_works = i; return; }
        }
    }

    std::unique_ptr<Speech> m_speech;
    std::string m_target, m_last, m_shown;   // m_shown: o que já apareceu desta frase
    int         m_works = -1;
};

} // namespace dfiptv::subtitles
