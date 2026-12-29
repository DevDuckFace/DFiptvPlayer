#pragma once
// O modelo de fala, em cima da API C do NeMo-Speech.cpp (nemo_speech/asr.h, sem alterações).
// As DLLs são carregadas na hora, pelo caminho do pacote: o programa abre sem elas e pode
// dizer o que faltou.

#include "../Phrases.h"
#include "nemo_speech/asr.h"

#include <windows.h>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace dfiptv::subtitles {

// `key`: chave de i18n. what(): detalhe técnico para o log; nunca fala nem texto.
struct Failure : std::runtime_error {
    Failure(const char* k, const std::string& detail) : std::runtime_error(detail), key(k) {}
    const char* key;
};

template <class F> void load(HMODULE dll, const char* name, F& f) {
    f = dll ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(dll, name))) : nullptr;
    if (!f) throw Failure("subtitles.error.start", std::string("falta ") + name);
}

struct Heard {
    std::string text;             // desde o último `final`
    int64_t     nowMs = 0;        // até onde o áudio foi processado, desde a abertura do fluxo
    std::string language;         // rótulo do modelo, quando há só um
    bool        final = false;    // pausa na fala: a próxima resposta começa do zero
    std::vector<Unit> units;      // as palavras de `text` com a hora de cada uma, se ele a informa
};

// Quem ouve: o Nemotron (Speech, aqui), um modelo que transcreve trechos (ChunkSpeech.h) ou o
// TinyASR (TinySpeech.h).
class Ear {
public:
    virtual ~Ear() = default;
    virtual bool isOpen() const = 0;
    virtual void open(const std::string& language) = 0;        // "pt-BR"... ou "auto"
    virtual void push(const float* samples, size_t count) = 0; // 16 kHz
    // Som tratado, e ele sem o limitador: só interessa a quem procura as pausas pelo volume.
    virtual void push(const float* samples, const float* /*loose*/, size_t count) { push(samples, count); }
    virtual bool next(Heard& out) = 0;
    virtual void close() = 0;
    // Descobre o idioma sozinho a cada frase e escreve várias palavras de uma vez: não há por que
    // reabrir ao fixar o idioma, e o rótulo dele vale mesmo antes do fim da frase.
    virtual bool byPhrase() const { return false; }
    virtual void setTarget(const std::string&) {}   // o idioma da legenda: "pt"...
    // Informa o idioma em Heard::language. Se não, vale o que o texto mostrar, e traduz mesmo sem saber.
    virtual bool tellsLanguage() const { return true; }
    // Heard::language vale mais que o texto como prova do idioma.
    virtual bool sureOfLanguage() const { return false; }
    // As respostas chegam quando ficam prontas, não dentro de next(): é preciso perguntar mesmo sem som novo.
    virtual bool async() const { return false; }
    virtual uint64_t lostMs() const { return 0; }   // som que ele pulou por não dar conta
};

class Speech : public Ear {
public:
    // `model`: nome do arquivo, na pasta atual. As ggml já têm de estar carregadas. `gpu`: -1 = processador e RAM.
    Speech(const std::wstring& dllDir, const char* model, int gpu) {
        const HMODULE dll = LoadLibraryW((dllDir + L"\\nemo_speech_asr_c-3.dll").c_str());
        load(dll, "nemo_speech_asr_version", version);
        load(dll, "nemo_speech_asr_create", create);
        load(dll, "nemo_speech_asr_destroy", destroy);
        load(dll, "nemo_speech_asr_recognition_options_default", optionsDefault);
        load(dll, "nemo_speech_asr_streaming_recognize", open_);
        load(dll, "nemo_speech_asr_recognize_f32", recognize_);
        load(dll, "nemo_speech_asr_stream_push_f32", push_);
        load(dll, "nemo_speech_asr_stream_next", next_);
        load(dll, "nemo_speech_asr_stream_close", close_);
        load(dll, "nemo_speech_asr_result_is_final", isFinal);
        load(dll, "nemo_speech_asr_result_alternative_count", alternatives);
        load(dll, "nemo_speech_asr_result_transcript", transcript);
        load(dll, "nemo_speech_asr_result_audio_processed", processed);
        load(dll, "nemo_speech_asr_result_language_count", languageCount);
        load(dll, "nemo_speech_asr_result_language_code", languageCode);
        load(dll, "nemo_speech_asr_result_destroy", destroyResult);
        // Este módulo roda com o ggml do llama.cpp, e só estas duas versões foram testadas juntas.
        if (version() != std::string("nemo-speech-asr 0.4.0")) throw Failure("subtitles.error.start", "versao do modulo de fala");

        nemo_speech_asr_backend_config    backend{sizeof backend, gpu};
        nemo_speech_asr_model_config      file{sizeof file, model, nullptr};
        nemo_speech_asr_streaming_config  streaming{sizeof streaming, .16f, 1.92f, 1.92f, 3};   // blocos de 0,32 s
        nemo_speech_asr_endpointing_config pauses{sizeof pauses, true, false, 500};
        nemo_speech_asr_recognizer_config config{};
        config.size = sizeof config;
        config.backend = &backend;
        config.model = &file;
        config.streaming = &streaming;
        config.endpointing = &pauses;
        auto e = create(&config, &m_recognizer);
        if (e && !memory(e)) {   // os que não transcrevem ao vivo podem recusar estas duas
            config.streaming = nullptr;
            config.endpointing = nullptr;
            m_recognizer = nullptr;
            e = create(&config, &m_recognizer);
        }
        if (e) fail(e);
    }
    ~Speech() override {
        close();
        if (m_recognizer) destroy(m_recognizer);
    }
    Speech(const Speech&) = delete;
    Speech& operator=(const Speech&) = delete;

    bool isOpen() const override { return m_stream != nullptr; }
    void open(const std::string& language) override { if (const auto e = start(language)) fail(e); }
    // Transcreve ao vivo? Se sim, fica aberto. Se não, só trechos prontos, com recognize().
    bool live() {
        const auto e = start("auto");
        if (e && memory(e)) fail(e);
        return !e;
    }
    // Um trecho pronto. false = ele não aceita este idioma ("" = nenhum); com `last`, vira falha.
    bool recognize(const float* samples, size_t count, const std::string& language, Heard& out, bool last) {
        auto o = optionsDefault();
        o.language_code = language.empty() ? nullptr : language.c_str();
        o.enable_automatic_punctuation = true;
        nemo_speech_asr_result* r = nullptr;
        const auto e = recognize_(m_recognizer, &o, samples, count, 16000, &r);
        if (e == NEMO_SPEECH_ASR_ERROR_INVALID_ARGUMENT && !last) return false;
        if (e) fail(e);
        if (r) { read(r, out); destroyResult(r); }
        return true;
    }

private:
    nemo_speech_asr_status start(const std::string& language) {
        close();
        auto o = optionsDefault();
        o.language_code = language.c_str();
        o.interim_results = true;
        o.enable_automatic_punctuation = true;
        auto e = open_(m_recognizer, &o, &m_stream);
        for (const char* other : {"en-US", static_cast<const char*>(nullptr)}) {   // o modelo só de inglês não aceita os outros
            if (!e || memory(e)) break;
            o.language_code = other;
            e = open_(m_recognizer, &o, &m_stream);
        }
        return e;
    }
    void read(const nemo_speech_asr_result* r, Heard& out) const {
        if (!alternatives(r)) return;
        out.text = transcript(r, 0);
        if (languageCount(r, 0) == 1) out.language = languageCode(r, 0, 0);
    }

public:
    void push(const float* samples, size_t count) override {
        if (count) if (const auto e = push_(m_stream, samples, count, 16000)) fail(e);
    }
    bool next(Heard& out) override {
        nemo_speech_asr_result* r = nullptr;
        if (const auto e = next_(m_stream, &r)) fail(e);
        if (!r) return false;
        out = {};
        out.final = isFinal(r);
        out.nowMs = int64_t(processed(r) * 1000.0);
        read(r, out);
        destroyResult(r);
        return true;
    }
    void close() override {
        if (m_stream) close_(m_stream);
        m_stream = nullptr;
    }

private:
    static bool memory(nemo_speech_asr_status e) { return e == NEMO_SPEECH_ASR_ERROR_OUT_OF_MEMORY || e == NEMO_SPEECH_ASR_ERROR_RESOURCE_EXHAUSTED; }
    [[noreturn]] void fail(nemo_speech_asr_status e) {
        throw Failure(memory(e) ? "subtitles.error.memory" : "subtitles.error.start", "fala, codigo " + std::to_string(int(e)));
    }

    decltype(&nemo_speech_asr_version)                     version;
    decltype(&nemo_speech_asr_create)                      create;
    decltype(&nemo_speech_asr_destroy)                     destroy;
    decltype(&nemo_speech_asr_recognition_options_default) optionsDefault;
    decltype(&nemo_speech_asr_streaming_recognize)         open_;
    decltype(&nemo_speech_asr_recognize_f32)               recognize_;
    decltype(&nemo_speech_asr_stream_push_f32)             push_;
    decltype(&nemo_speech_asr_stream_next)                 next_;
    decltype(&nemo_speech_asr_stream_close)                close_;
    decltype(&nemo_speech_asr_result_is_final)             isFinal;
    decltype(&nemo_speech_asr_result_alternative_count)    alternatives;
    decltype(&nemo_speech_asr_result_transcript)           transcript;
    decltype(&nemo_speech_asr_result_audio_processed)      processed;
    decltype(&nemo_speech_asr_result_language_count)       languageCount;
    decltype(&nemo_speech_asr_result_language_code)        languageCode;
    decltype(&nemo_speech_asr_result_destroy)              destroyResult;
    nemo_speech_asr_recognizer* m_recognizer = nullptr;
    nemo_speech_asr_stream*     m_stream = nullptr;
};

} // namespace dfiptv::subtitles
