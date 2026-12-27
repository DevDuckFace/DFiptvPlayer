#pragma once
// Converte o áudio para 16 kHz, a taxa do modelo de fala. Os blocos podem ter qualquer tamanho.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <numeric>
#include <vector>

namespace dfiptv::subtitles {

class Resampler {
public:
    static constexpr int kRate = 16000;

    explicit Resampler(int rate) : m_rate(rate) {
        const int g = std::gcd(rate, kRate);
        m_up = kRate / g;
        m_down = rate / g;
        const double cut = std::min(1.0, double(m_up) / m_down) * 0.94;
        m_half = int(std::ceil(16 / cut));
        m_in.assign(size_t(m_half - 1), 0.f);
        m_taps.resize(size_t(m_up) * size_t(2 * m_half));
        for (int p = 0; p < m_up; ++p) {
            double sum = 0;
            float* taps = &m_taps[size_t(p) * size_t(2 * m_half)];
            for (int k = 0; k < 2 * m_half; ++k) {
                const double x = k - (m_half - 1) - double(p) / m_up, a = std::numbers::pi * cut * x;
                const double window = 0.5 + 0.5 * std::cos(std::numbers::pi * std::clamp(x / m_half, -1.0, 1.0));
                const double v = (std::abs(a) < 1e-9 ? 1.0 : std::sin(a) / a) * window;
                taps[k] = float(v);
                sum += v;
            }
            for (int k = 0; k < 2 * m_half; ++k) taps[k] = float(taps[k] / sum);
        }
    }
    int rate() const { return m_rate; }

    // Junta a `out` as amostras que já dá para calcular.
    void push(const std::vector<float>& in, std::vector<float>& out) {
        if (m_up == m_down) { out.insert(out.end(), in.begin(), in.end()); return; }
        m_in.insert(m_in.end(), in.begin(), in.end());
        const size_t width = size_t(2 * m_half);
        for (; m_at + width <= m_in.size(); m_phase += m_down, m_at += size_t(m_phase / m_up), m_phase %= m_up) {
            const float* taps = &m_taps[size_t(m_phase) * width];
            float v = 0;
            for (size_t k = 0; k < width; ++k) v += taps[k] * m_in[m_at + k];
            out.push_back(v);
        }
        const size_t done = std::min(m_at, m_in.size());
        m_in.erase(m_in.begin(), m_in.begin() + ptrdiff_t(done));
        m_at -= done;
    }

private:
    int                m_rate, m_up = 1, m_down = 1, m_half = 1, m_phase = 0;
    size_t             m_at = 0;
    std::vector<float> m_in, m_taps;
};

} // namespace dfiptv::subtitles
