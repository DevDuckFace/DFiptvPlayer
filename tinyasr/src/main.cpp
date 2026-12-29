// dfiptv-tinyasr: speech recognition and spoken-language detection with TinyASR, for another program to use through
// its standard input and output. The protocol is in ../README.md. It opens no window, no file besides the models it
// is told to load, and no network connection.
//
// Copyright (C) 2026 DevDuckFace
// This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
// License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later
// version. It comes with ABSOLUTELY NO WARRANTY. See ../LICENSE.

#include "../tinyasr/include/tinyasr.h"
#include "../tinyasr/include/tinylid.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kProtocol = 1;
enum : uint32_t { kOpen = 1, kAudio, kClose, kDetect, kReady = 100, kEvents, kLanguage, kError };
constexpr size_t kRate = 16000, kStep = kRate * 160 / 1000;

HANDLE g_in, g_out;

struct Frame {
    uint32_t          type = 0;
    std::vector<char> data;
    size_t            at = 0;

    uint32_t number() {
        uint32_t v = 0;
        if (data.size() - at >= 4) { std::memcpy(&v, data.data() + at, 4); at += 4; }
        return v;
    }
    std::string text() {
        const size_t n = std::min<size_t>(number(), data.size() - at);
        std::string s(data.data() + at, n);
        at += n;
        return s;
    }
    std::vector<float> samples() {
        std::vector<float> v((data.size() - at) / 4);
        if (!v.empty()) std::memcpy(v.data(), data.data() + at, v.size() * 4);
        return v;
    }
};

bool readAll(void* to, size_t size) {
    for (size_t at = 0; at < size;) {
        DWORD n = 0;
        if (!ReadFile(g_in, static_cast<char*>(to) + at, DWORD(size - at), &n, nullptr) || !n) return false;
        at += n;
    }
    return true;
}
bool read(Frame& f) {
    uint32_t head[2]{};
    if (!readAll(head, sizeof head) || head[1] > (64u << 20)) return false;
    f = {};
    f.type = head[0];
    f.data.resize(head[1]);
    return readAll(f.data.data(), f.data.size());
}

struct Reply {
    std::string data;
    Reply& raw(const void* p, size_t n) { data.append(static_cast<const char*>(p), n); return *this; }
    template <class T> Reply& put(T v) { return raw(&v, sizeof v); }
    Reply& text(const std::string& s) { return put(uint32_t(s.size())).raw(s.data(), s.size()); }
};
void send(uint32_t type, const Reply& r) {
    static std::mutex one;
    std::lock_guard lock(one);
    const uint32_t head[2] = {type, uint32_t(r.data.size())};
    std::string all(reinterpret_cast<const char*>(head), sizeof head);
    all += r.data;
    for (size_t at = 0; at < all.size();) {
        DWORD n = 0;
        if (!WriteFile(g_out, all.data() + at, DWORD(all.size() - at), &n, nullptr) || !n) ExitProcess(0);   // the other side is gone
        at += n;
    }
}
void fail(uint32_t id, const std::string& what) { send(kError, Reply().put(id).text(what)); }

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::vector<uint8_t> bytesOf(const std::string& path) {
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), int(w.size()));
    std::ifstream in(w.c_str(), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Frames for one thread, in order.
class Queue {
public:
    // `restart`: what is still waiting belongs to a stream nobody wants any more.
    void push(Frame f, bool restart) {
        {
            std::lock_guard lock(m_mutex);
            if (restart) m_frames.clear();
            m_frames.push_back(std::move(f));
        }
        m_ready.notify_one();
    }
    Frame pop() {
        std::unique_lock lock(m_mutex);
        m_ready.wait(lock, [&] { return !m_frames.empty(); });
        Frame f = std::move(m_frames.front());
        m_frames.pop_front();
        return f;
    }

private:
    std::mutex              m_mutex;
    std::condition_variable m_ready;
    std::deque<Frame>       m_frames;
};

// One stream at a time.
class Recognizer {
public:
    Recognizer(std::string vad, uint32_t threads) : m_vad(std::move(vad)), m_threads(threads) {}

    void open(uint32_t id, const std::string& language, const std::string& model) {
        close();
        m_id = id;
        char err[512] = "";
        if (model != m_path) {   // the last model stays loaded: the next stream is often in the same language
            tinyasr_free(m_models);
            m_models = tinyasr_load_file(model.c_str(), m_vad.c_str(), err, sizeof err);
            m_path = m_models ? model : "";
            if (!m_models) return fail(id, err);
            if (m_threads > 1) tinyasr_set_threads(m_models, m_threads);
        }
        m_session = tinyasr_session_new(m_models, language.c_str(), now, 0, 0, err, sizeof err);
        if (!m_session) return fail(id, err);
        m_heard = 0;
    }
    void hear(const std::vector<float>& samples) {
        if (!m_session) return;
        m_rest.insert(m_rest.end(), samples.begin(), samples.end());
        size_t at = 0;
        for (; m_rest.size() - at >= kStep; at += kStep) {
            const char* events = tinyasr_session_push(m_session, m_rest.data() + at, kStep);
            m_heard += kStep;
            send(kEvents, Reply().put(m_id).put(uint64_t(m_heard)).text(events ? events : "[]"));
        }
        m_rest.erase(m_rest.begin(), m_rest.begin() + ptrdiff_t(at));
    }
    void close() {
        tinyasr_session_free(m_session);
        m_session = nullptr;
        m_rest.clear();
    }

private:
    const std::string  m_vad;
    const uint32_t     m_threads;
    std::string        m_path;
    tinyasr_models*    m_models = nullptr;
    tinyasr_session*   m_session = nullptr;
    uint32_t           m_id = 0;
    size_t             m_heard = 0;
    std::vector<float> m_rest;
};

void detect(const TinylidModel* lid, uint32_t id, const std::vector<float>& audio) {
    std::vector<float> speech(audio.size());
    const int64_t n = audio.empty() ? 0 : tinylid_speech(lid, audio.data(), audio.size(), speech.data());
    if (n < 0) return fail(id, "language detection");
    Reply r;
    r.put(id).put(uint32_t(n * 1000 / int64_t(kRate)));
    std::vector<float> p(tinylid_num_languages(lid));
    std::vector<uint32_t> order;
    // Under half a second there is nothing to tell.
    if (n >= int64_t(kRate / 2) && tinylid_predict(lid, speech.data(), size_t(n), uint32_t(kRate), 0, p.data()) == 0)
        for (uint32_t i = 0; i < p.size(); ++i) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return p[a] > p[b]; });
    if (order.size() > 5) order.resize(5);
    r.put(uint32_t(order.size()));
    for (const uint32_t i : order) r.put(p[i]).text(tinylid_language(lid, i));
    send(kLanguage, r);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) return 2;   // <silero_vad.onnx> <tinylid.bin> <threads>
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    g_in = GetStdHandle(STD_INPUT_HANDLE);
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    const auto lidBytes = bytesOf(argv[2]), vadBytes = bytesOf(argv[1]);
    TinylidModel* lid = tinylid_load(lidBytes.data(), lidBytes.size());
    if (!lid || tinylid_set_vad(lid, vadBytes.data(), vadBytes.size()) != 0) {
        fail(0, "language detection model");
        return 1;
    }
    Queue speech, language;
    std::thread([&] {
        Recognizer ear(argv[1], uint32_t(std::clamp(atoi(argv[3]), 1, 16)));
        for (;;) {
            Frame f = speech.pop();
            if (f.type == kOpen) {
                const uint32_t id = f.number();
                const std::string code = f.text();
                ear.open(id, code, f.text());
            } else if (f.type == kAudio) ear.hear(f.samples());
            else ear.close();
        }
    }).detach();
    std::thread([&] {
        for (;;) {
            Frame f = language.pop();
            const uint32_t id = f.number();
            detect(lid, id, f.samples());
        }
    }).detach();
    send(kReady, Reply().put(kProtocol));
    for (Frame f; read(f);) {
        const uint32_t type = f.type;
        if (type == kDetect) language.push(std::move(f), true);
        else if (type >= kOpen && type <= kClose) speech.push(std::move(f), type != kAudio);
    }
    ExitProcess(0);   // the other side closed: the threads may be in the middle of something
}
