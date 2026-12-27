#pragma once
// Ouve so o som que ESTE processo emite (process loopback, Windows 10 2004+), sem
// captar outros programas e sem depender do volume da caixa de som.
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>
#include <vector>
#pragma comment(lib, "mmdevapi")
#pragma comment(lib, "ole32")

class ProcessAudio {
public:
    static constexpr int kRate = 48000;

    bool start() {
        m_thread = std::thread([this] { run(); });
        for (int i = 0; i < 300 && m_state == 0; ++i) Sleep(10);
        return m_state == 1;
    }
    ~ProcessAudio() { m_quit = true; if (m_thread.joinable()) m_thread.join(); }

    // Amplitude (0..1) de um tom nos ultimos `ms`.
    double tone(double freq, int ms) const {
        const std::vector<float> v = last(ms);
        double re = 0, im = 0;
        for (size_t i = 0; i < v.size(); ++i) {
            const double a = 2 * 3.14159265358979 * freq * (double)i / kRate;
            const double w = 0.5 - 0.5 * std::cos(2 * 3.14159265358979 * (double)i / (double)v.size());   // Hann
            re += v[i] * w * std::cos(a); im += v[i] * w * std::sin(a);
        }
        return v.empty() ? 0 : 4 * std::sqrt(re * re + im * im) / (double)v.size();
    }
    double rms(int ms) const {
        const std::vector<float> v = last(ms);
        double s = 0; for (float x : v) s += x * x;
        return v.empty() ? 0 : std::sqrt(s / (double)v.size());
    }
    void clear() { std::lock_guard<std::mutex> l(m_mutex); m_data.clear(); m_lastPacket = GetTickCount64(); }

private:
    struct Handler : IActivateAudioInterfaceCompletionHandler, IAgileObject {
        std::atomic<long> refs{1};
        HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        STDMETHODIMP QueryInterface(REFIID id, void** out) override {
            if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
                *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            else if (id == __uuidof(IAgileObject)) *out = static_cast<IAgileObject*>(this);
            else { *out = nullptr; return E_NOINTERFACE; }
            AddRef();
            return S_OK;
        }
        STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
        STDMETHODIMP_(ULONG) Release() override { return --refs; }   // vive na pilha de run()
        STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override { SetEvent(done); return S_OK; }
    };

    // Sem som tocando o Windows nao entrega pacotes: o tempo passado conta como silencio.
    std::vector<float> last(int ms) const {
        std::lock_guard<std::mutex> l(m_mutex);
        const size_t n = (size_t)kRate * ms / 1000;
        const size_t gap = std::min(n, (size_t)(std::max<ULONGLONG>(60, GetTickCount64() - m_lastPacket) - 60) * kRate / 1000);
        std::vector<float> v(n, 0.0f);
        const size_t take = std::min(n - gap, m_data.size());
        std::copy(m_data.end() - (std::ptrdiff_t)take, m_data.end(), v.begin() + (std::ptrdiff_t)(n - gap - take));
        return v;
    }

    void run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        AUDIOCLIENT_ACTIVATION_PARAMS params{};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
        params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        PROPVARIANT pv{};
        pv.vt = VT_BLOB;
        pv.blob.cbSize = sizeof(params);
        pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
        Handler handler;
        IActivateAudioInterfaceAsyncOperation* op = nullptr;
        IUnknown* unknown = nullptr;
        IAudioClient* client = nullptr;
        IAudioCaptureClient* capture = nullptr;
        HRESULT inner = E_FAIL;
        WAVEFORMATEX fmt{WAVE_FORMAT_PCM, 2, kRate, kRate * 4, 4, 16, 0};
        const bool ok =
            SUCCEEDED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, &handler, &op)) &&
            WaitForSingleObject(handler.done, 3000) == WAIT_OBJECT_0 &&
            SUCCEEDED(op->GetActivateResult(&inner, &unknown)) && SUCCEEDED(inner) &&
            SUCCEEDED(unknown->QueryInterface(&client)) &&
            SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, &fmt, nullptr)) &&
            SUCCEEDED(client->GetService(IID_PPV_ARGS(&capture))) && SUCCEEDED(client->Start());
        m_lastPacket = GetTickCount64();
        m_state = ok ? 1 : 2;
        while (ok && !m_quit) {
            Sleep(10);
            UINT32 frames = 0;
            BYTE* data = nullptr;
            DWORD flags = 0;
            while (SUCCEEDED(capture->GetNextPacketSize(&frames)) && frames > 0 &&
                   SUCCEEDED(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                std::lock_guard<std::mutex> l(m_mutex);
                const short* s = reinterpret_cast<const short*>(data);
                for (UINT32 i = 0; i < frames; ++i)
                    m_data.push_back((flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : (s[2 * i] + s[2 * i + 1]) / 65536.0f);
                if (m_data.size() > (size_t)kRate * 6) m_data.erase(m_data.begin(), m_data.end() - kRate * 4);
                m_lastPacket = GetTickCount64();
                capture->ReleaseBuffer(frames);
            }
        }
        if (client) client->Stop();
        if (capture) capture->Release();
        if (client) client->Release();
        if (unknown) unknown->Release();
        if (op) op->Release();
        CoUninitialize();
    }

    std::thread        m_thread;
    std::atomic<int>   m_state{0};
    std::atomic<bool>  m_quit{false};
    mutable std::mutex m_mutex;
    std::vector<float> m_data;
    ULONGLONG          m_lastPacket = 0;
};
