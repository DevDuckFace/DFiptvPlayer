#pragma once
// O que é comum a quem só transcreve trechos prontos: corta o som em frases e manda a atual de novo,
// inteira, a cada passo. Quem transcreve é a classe filha.

#include "../SpeechCutter.h"
#include "Speech.h"

#include <algorithm>
#include <chrono>

namespace dfiptv::subtitles {

class PieceEar : public Ear {
public:
    bool isOpen() const override { return m_open; }
    void open(const std::string&) override { close(); m_open = true; }   // o idioma é descoberto a cada frase
    void close() override {
        SpeechCutter::Limits l;
        l.stepMs = kStepMs;
        m_cutter = SpeechCutter(l);
        forget();
        m_open = false;
    }
    void push(const float* samples, size_t count) override { m_cutter.push(samples, count); }
    void push(const float* samples, const float* loose, size_t count) override { m_cutter.push(samples, count, loose); }
    bool next(Heard& out) override {
        SpeechCutter::Piece p;
        if (!m_cutter.next(p)) return false;
        const auto began = std::chrono::steady_clock::now();
        out = {};
        out.final = p.final;
        out.nowMs = (m_cutter.start() + int64_t(p.end)) * 1000 / SpeechCutter::kRate;
        hear(m_cutter.audio().data(), p, int(p.end * 1000 / SpeechCutter::kRate), out);
        if (p.final) {
            m_cutter.done(p);
            forget();
        }
        const int costMs = int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
        m_cutter.setStep(std::max(kStepMs, costMs * 3 / 2));   // placa ocupada: passos maiores, sem fila
        return true;
    }
    bool byPhrase() const override { return true; }

protected:
    static constexpr int kStepMs = 640;
    static constexpr int kTrustMs = 2000;   // com menos som que isso, nem o idioma é certo

    // Transcreve o som até p.end e preenche o texto e o idioma. Antes do `final`, o texto só cresce.
    virtual void hear(const float* audio, const SpeechCutter::Piece& p, int lengthMs, Heard& out) = 0;
    virtual void forget() {}   // a frase acabou

private:
    SpeechCutter m_cutter;
    bool         m_open = false;
};

} // namespace dfiptv::subtitles
