#pragma once
// O "som de captação": o que se faz com a cópia do som que vai para o modelo de fala. Equalização
// simples, que tira grave e batida e realça a voz, e volume com limitador. Só contas, sem IA; o som que
// a pessoa ouve no vídeo não passa por aqui.
//
// Sem nada ligado, as amostras saem idênticas. O estado segue de um bloco para o outro, e o tamanho
// deles não muda o resultado.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace dfiptv::subtitles {

class CaptureFilter {
public:
    static constexpr int   kRate = 16000;
    static constexpr float kCeiling = .95f;

    // Muda em rampa, sem estalo.
    void set(int volume, bool cutBackground) {
        m_gainTo = float(volume) / 100.f;
        m_mixTo = cutBackground ? 1.f : 0.f;
    }
    void reset() {   // outro canal
        for (auto& b : m_bands) b.a = b.b = 0;
        m_gain = m_gainTo;
        m_mix = m_mixTo;
        m_limit = 1;
    }
    bool active() const { return m_gain != 1 || m_gainTo != 1 || m_mix != 0 || m_mixTo != 0 || m_limit != 1; }

    // Trata `x` no lugar. `loose` recebe o mesmo som, sem o limitador: ele achata a diferença entre a
    // voz e o fundo, da qual depende quem procura as pausas (SpeechCutter.h).
    void run(float* x, float* loose, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            if (!active()) {   // também no meio do bloco, quando a rampa de volta termina
                for (auto& b : m_bands) b.a = b.b = 0;
                std::copy(x + i, x + n, loose + i);
                return;
            }
            const float dry = std::isfinite(x[i]) ? std::clamp(x[i], -4.f, 4.f) : 0.f;
            double wet = dry;
            for (auto& b : m_bands) wet = b.step(wet);
            m_mix = toward(m_mix, m_mixTo, 1.f / kRamp);
            m_gain = toward(m_gain, m_gainTo, (kMaxGain - 1) / kRamp);
            const float y = (dry + m_mix * (float(wet) - dry)) * m_gain;
            loose[i] = y;
            // Desce na hora e volta em uns 200 ms. De volta ao padrão, só acaba de soltar.
            m_limit += (1 - m_limit) * kRelease;
            if (m_limit > .9995f) m_limit = 1;
            if ((m_gain != 1 || m_mix != 0) && std::abs(y) * m_limit > kCeiling) m_limit = kCeiling / std::abs(y);
            x[i] = y * m_limit;
        }
    }

private:
    static constexpr float kRamp = kRate * .02f, kMaxGain = 5;
    static constexpr float kRelease = 1.f / (kRate * .2f);

    static float toward(float v, float to, float step) { return v < to ? std::min(to, v + step) : std::max(to, v - step); }

    // Um filtro de 2ª ordem (fórmulas do "Audio EQ Cookbook", de R. Bristow-Johnson).
    struct Band {
        enum Kind { HighPass, LowShelf, Peak, HighShelf };
        double b0, b1, b2, a1, a2, a = 0, b = 0;

        Band(Kind kind, double hz, double q, double db = 0) {
            const double w = 2 * std::numbers::pi * hz / kRate, c = std::cos(w), al = std::sin(w) / (2 * q), A = std::pow(10, db / 40), r = 2 * std::sqrt(A) * al;
            double a0 = 1 + al;
            a1 = -2 * c;
            a2 = 1 - al;
            if (kind == HighPass) {
                b0 = b2 = (1 + c) / 2;
                b1 = -(1 + c);
            } else if (kind == Peak) {
                b0 = 1 + al * A; b1 = -2 * c; b2 = 1 - al * A;
                a0 = 1 + al / A; a2 = 1 - al / A;
            } else {
                const double s = kind == LowShelf ? 1 : -1;   // a aguda é a grave espelhada
                b0 = A * (A + 1 - s * (A - 1) * c + r);
                b1 = s * 2 * A * (A - 1 - s * (A + 1) * c);
                b2 = A * (A + 1 - s * (A - 1) * c - r);
                a0 = A + 1 + s * (A - 1) * c + r;
                a1 = s * -2 * (A - 1 + s * (A + 1) * c);
                a2 = A + 1 + s * (A - 1) * c - r;
            }
            for (double* v : {&b0, &b1, &b2, &a1, &a2}) *v /= a0;
        }
        double step(double x) {
            const double y = b0 * x + a;
            a = tiny(b1 * x - a1 * y + b);
            b = tiny(b2 * x - a2 * y);
            return y;
        }
        static double tiny(double v) { return std::abs(v) < 1e-20 ? 0 : v; }   // números minúsculos demais deixam a conta lenta
    };

    Band  m_bands[5] = {{Band::HighPass, 150, .5412}, {Band::HighPass, 150, 1.3066},   // juntos, Butterworth de 4ª ordem
                        {Band::LowShelf, 300, .7071, -6}, {Band::Peak, 2500, .8, 4}, {Band::HighShelf, 4000, .7071, 3}};
    float m_gain = 1, m_gainTo = 1, m_mix = 0, m_mixTo = 0, m_limit = 1;
};

} // namespace dfiptv::subtitles
