#pragma once
// Fala com um modelo que só transcreve trechos prontos (Qwen3-ASR), no llama-server oficial. Por
// fora é igual ao Speech.h: entra som, saem respostas em que o texto só cresce até o `final`.

#include "../Phrases.h"
#include "../SpeechCutter.h"
#include "Server.h"

namespace dfiptv::subtitles {

class ChunkSpeech : public Ear {
public:
    struct Rules {
        int stepMs = 640;
        int hold = 2;          // as últimas palavras ainda podem mudar, e esperam
        int doubt = 6;         // palavras que ele escreve de novo a cada vez; as anteriores são o começo da resposta
        int trustMs = 2000;    // com menos som que isso, nem o idioma é certo
    };
    ChunkSpeech(const std::wstring& serverDir, const std::wstring& model, const std::wstring& mmproj, Rules rules = {})
        : m_server(serverDir, model, mmproj), m_rules(rules) {
        const auto props = m_server.ask("/props", nullptr, never);
        m_mark = props.is_object() ? props.value("media_marker", "") : "";
        if (m_mark.empty()) throw Failure("subtitles.model.unsupported", "fala, servidor: o modelo nao ouve");
        for (const int seconds : {2, 11})   // aquece a placa
            transcribe(std::vector<float>(size_t(seconds) * SpeechCutter::kRate).data(), size_t(seconds) * SpeechCutter::kRate, {});
    }

    bool isOpen() const override { return m_open; }
    void open(const std::string&) override { close(); m_open = true; }   // ele descobre o idioma a cada frase
    void close() override {
        SpeechCutter::Limits l;
        l.stepMs = m_rules.stepMs;
        m_cutter = SpeechCutter(l);
        m_begun.clear();
        m_open = false;
    }
    void push(const float* samples, size_t count) override { m_cutter.push(samples, count); }
    bool next(Heard& out) override {
        SpeechCutter::Piece p;
        if (!m_cutter.next(p)) return false;
        const auto began = std::chrono::steady_clock::now();
        const int length = int(p.end * 1000 / SpeechCutter::kRate);
        const std::string raw = transcribe(m_cutter.audio().data(), p.end, m_begun);
        const AsrAnswer all = AsrAnswer::read(raw);
        out = {};
        out.final = p.final;
        out.nowMs = (m_cutter.start() + int64_t(p.end)) * 1000 / SpeechCutter::kRate;
        out.language = codeOf(all.language);
        if (p.final) {
            out.text = all.text;
            m_cutter.done(p);
            m_begun.clear();
        } else if (length >= m_rules.trustMs) {
            out.text = AsrAnswer::read(sure(raw, p.breath ? 0 : m_rules.hold, false)).text;
            const std::string begun = sure(raw, m_rules.doubt, true);
            if (begun.size() > m_begun.size()) m_begun = begun;
        }
        m_costMs = int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
        m_cutter.setStep(std::max(m_rules.stepMs, m_costMs * 3 / 2));   // placa ocupada: passos maiores, sem fila
        return true;
    }
    bool byPhrase() const override { return true; }
    double share(double) const override { return m_costMs / 2500.; }   // até 1 s por resposta está bom; 2 s já é demais

private:
    static bool never() { return false; }
    static std::string codeOf(const std::string& name) {
        static const std::map<std::string, const char*> kCodes = {
            {"Chinese", "zh"}, {"English", "en"}, {"Cantonese", "zh"}, {"Arabic", "ar"}, {"German", "de"}, {"French", "fr"}, {"Spanish", "es"},
            {"Portuguese", "pt"}, {"Indonesian", "id"}, {"Italian", "it"}, {"Korean", "ko"}, {"Russian", "ru"}, {"Thai", "th"}, {"Vietnamese", "vi"},
            {"Japanese", "ja"}, {"Turkish", "tr"}, {"Hindi", "hi"}, {"Malay", "ms"}, {"Dutch", "nl"}, {"Swedish", "sv"}, {"Danish", "da"},
            {"Finnish", "fi"}, {"Polish", "pl"}, {"Czech", "cs"}, {"Filipino", "tl"}, {"Persian", "fa"}, {"Greek", "el"}, {"Romanian", "ro"},
            {"Hungarian", "hu"}, {"Macedonian", "mk"}};
        const auto it = kCodes.find(name);
        return it == kCodes.end() ? "" : it->second;
    }

    // A resposta sem as últimas `hold` palavras. `whole`: só termina onde não parte um token, porque
    // o modelo vai continuar dali: antes de um espaço ou depois da pontuação chinesa.
    static std::string sure(const std::string& raw, int hold, bool whole) {
        const size_t head = raw.find("<asr_text>");
        if (head == std::string::npos) return {};
        const size_t from = head + 10;
        const std::string_view text = std::string_view(raw).substr(from);
        std::vector<std::pair<size_t, bool>> ends;   // onde cada palavra termina
        char32_t last = 0;
        for (size_t i = 0, before = 0; i < text.size(); before = i) {
            const char32_t c = nextChar(text, i);
            if (before && (c == ' ' || (isWide(c) && !isWidePunct(c)))) ends.push_back({from + before, c == ' ' ? !isWide(last) : isWidePunct(last)});
            last = c;
        }
        if (!hold) {   // numa pausa curta todas estão inteiras; só o ponto final ainda pode virar vírgula
            size_t end = raw.size();
            while (end > from && std::string_view(" .,?!").find(raw[end - 1]) != std::string_view::npos) --end;
            for (const char* wide : {"。", "，", "？", "！"}) if (end >= from + 3 && raw.compare(end - 3, 3, wide) == 0) end -= 3;
            return raw.substr(0, end);
        }
        for (size_t k = ends.size(); k-- > 0;)
            if (int(ends.size() - k) >= hold && (ends[k].second || !whole)) return raw.substr(0, ends[k].first);
        return {};
    }

    std::string transcribe(const float* a, size_t n, const std::string& firm) {
        std::string wav = "RIFF....WAVEfmt ";
        const auto put = [&](uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) wav += char(v >> (8 * i)); };
        put(16, 4); put(1, 2); put(1, 2); put(SpeechCutter::kRate, 4); put(SpeechCutter::kRate * 2, 4); put(2, 2); put(16, 2);
        wav += "data";
        put(uint32_t(n * 2), 4);
        for (size_t i = 0; i < n; ++i) put(uint32_t(int(std::clamp(a[i], -1.f, 1.f) * 32767)), 2);
        const uint32_t riff = uint32_t(wav.size() - 8);
        for (int i = 0; i < 4; ++i) wav[size_t(4 + i)] = char(riff >> (8 * i));
        bool finished = false;
        const nlohmann::json prompt = {{"prompt_string", "<|im_start|>system\n<|im_end|>\n<|im_start|>user\n" + m_mark + "<|im_end|>\n<|im_start|>assistant\n" + firm},
                                       {"multimodal_data", {base64(wav)}}};
        // Ninguém fala mais que uns 12 tokens por segundo: passar disso é o modelo se repetindo.
        const std::string out = m_server.complete(prompt, 24 + int(n / (SpeechCutter::kRate / 12)), {}, never, finished);
        return finished ? firm + out : firm;
    }
    static std::string base64(const std::string& in) {
        static constexpr char k[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(in.size() * 4 / 3 + 4);
        for (size_t i = 0; i < in.size(); i += 3) {
            uint32_t v = 0;
            for (size_t j = 0; j < 3; ++j) v = v << 8 | (i + j < in.size() ? uint8_t(in[i + j]) : 0u);
            for (size_t j = 0; j < 4; ++j) out += i + j <= in.size() ? k[v >> (18 - 6 * j) & 63] : '=';
        }
        return out;
    }

    Server       m_server;
    Rules        m_rules;
    std::string  m_mark;
    SpeechCutter m_cutter;
    std::string  m_begun;   // o começo já certo da frase, com o idioma e a marca, como o modelo escreve
    int          m_costMs = 0;
    bool         m_open = false;
};

} // namespace dfiptv::subtitles
