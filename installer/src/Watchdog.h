#pragma once
// Vigia de um pedido WinHTTP: fecha-o se cancelarem ou se ficar tempo demais sem receber nada.
// Os prazos do próprio WinHTTP não cobrem tudo, e uma leitura parada não enxerga o cancelamento.

#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace dfiptv::setup {

inline constexpr double kStallSeconds = 30;                     // sem nenhum byte: derruba e tenta de novo
inline bool idleWorthShowing(double idle, double stall) { return idle >= stall / 6; }   // 5 s dos 30

class Watchdog {
public:
    // `onIdle(parado há, faltam)`, em segundos, vem de outra thread, uma vez por segundo.
    Watchdog(const std::atomic<bool>& cancel, double stallSeconds, std::function<void(int, int)> onIdle = {})
        : m_cancel(cancel), m_stall(stallSeconds), m_onIdle(std::move(onIdle)) {
        touch();
        m_thread = std::thread([this] {
            int shown = -1;
            while (!m_done) {
                const double quiet = idle();
                if (m_cancel || quiet > m_stall) {
                    m_fired = true;
                    closeRequest();
                } else if (m_onIdle && idleWorthShowing(quiet, m_stall) && static_cast<int>(quiet) != shown) {
                    shown = static_cast<int>(quiet);
                    m_onIdle(shown, static_cast<int>(m_stall - quiet) + 1);
                }
                Sleep(50);
            }
        });
    }
    ~Watchdog() {
        m_done = true;
        m_thread.join();
        closeRequest();
    }
    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

    void   touch() { m_last = now(); }
    double idle() const { return now() - m_last; }
    bool   fired() const { return m_fired; }
    void   setRequest(HINTERNET h) {   // passa a ser dono de `h`
        closeRequest();
        std::lock_guard lock(m_mutex);
        m_request = h;
    }

private:
    static double now() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void closeRequest() {
        std::lock_guard lock(m_mutex);
        if (m_request) WinHttpCloseHandle(m_request);
        m_request = nullptr;
    }
    const std::atomic<bool>&      m_cancel;
    const double                  m_stall;
    std::function<void(int, int)> m_onIdle;
    std::atomic<double>           m_last{0};
    std::atomic<bool>             m_done{false}, m_fired{false};
    std::mutex                    m_mutex;
    HINTERNET                     m_request = nullptr;
    std::thread                   m_thread;
};

} // namespace dfiptv::setup
