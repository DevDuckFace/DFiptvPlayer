#pragma once
// Fala com um modelo que só transcreve trechos prontos, no llama-server oficial: o Qwen3-ASR, que
// tem formato próprio e informa o idioma, ou qualquer outro que ouça, com mmproj ou sozinho, a quem se
// pede a transcrição por escrito. Por fora é igual ao Speech.h: entra som, saem respostas em que o texto só
// cresce até o `final`.

#include "../Phrases.h"
#include "../Language.h"
#include "../ModelFile.h"
#include "Dialogue.h"
#include "PieceEar.h"

namespace dfiptv::subtitles {

class ChunkSpeech : public PieceEar {
public:
    struct Rules {
        int hold = 2;          // as últimas palavras ainda podem mudar, e esperam
        int doubt = 6;         // palavras que ele escreve de novo a cada vez; as anteriores são o começo da resposta
    };
    ChunkSpeech(const std::wstring& serverDir, const std::wstring& model, const std::wstring& mmproj, Rules rules = {})
        : m_marked(ownFormat(model)), m_server(serverDir, model, mmproj, m_marked ? 1024 : 2048, true), m_rules(rules) {   // outros mmproj gastam mais tokens com o som
        const auto props = m_server.ask("/props", nullptr, never);
        m_mark = props.is_object() ? props.value("media_marker", "") : "";
        const auto senses = props.is_object() ? props.value("modalities", nlohmann::json::object()) : nlohmann::json::object();
        if (m_mark.empty() || (senses.is_object() && !senses.value("audio", !mmproj.empty()))) throw Failure("subtitles.model.no_audio", "fala, servidor: o modelo nao ouve");
        if (m_marked) m_talk = {"<|im_start|>system\n<|im_end|>\n<|im_start|>user\n", "<|im_end|>\n<|im_start|>assistant\n", false};
        else {   // o som entra depois do texto, como o Google pede para o Gemma
            const std::string place = "SOUND0GOES0HERE";
            m_talk = Dialogue::ask(m_server, "Transcribe the following speech segment in its original language. Only output the transcription, with no newlines.\n" + place, place);
        }
        for (const int seconds : {2, 11})   // aquece a placa
            transcribe(std::vector<float>(size_t(seconds) * SpeechCutter::kRate).data(), size_t(seconds) * SpeechCutter::kRate, {});
    }

    bool tellsLanguage() const override { return m_marked; }

private:
    void hear(const float* audio, const SpeechCutter::Piece& p, int lengthMs, Heard& out) override {
        const std::string raw = transcribe(audio, p.end, m_begun);
        const AsrAnswer all = AsrAnswer::read(raw);
        out.language = m_marked ? codeOf(all.language) : "";
        if (p.final) out.text = m_marked ? all.text : plainSpeech(raw, true);
        else if (lengthMs >= kTrustMs) {
            out.text = AsrAnswer::read(sure(raw, p.breath ? 0 : m_rules.hold, false)).text;
            const std::string begun = sure(raw, m_rules.doubt, true);
            if (begun.size() > m_begun.size()) m_begun = begun;
        }
    }
    void forget() override { m_begun.clear(); }

    static bool never() { return false; }
    // O formato do Qwen3-ASR ("language X<asr_text>...") está no modelo de conversa do arquivo.
    static bool ownFormat(const std::wstring& model) { return ModelFile::read(model).asrText; }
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
    std::string sure(const std::string& raw, int hold, bool whole) const {
        const size_t head = m_marked ? raw.find("<asr_text>") : 0;
        if (head == std::string::npos) return {};
        const size_t from = m_marked ? head + 10 : 0;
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
        const std::string sound = base64(wav);
        // Ninguém fala mais que uns 12 tokens por segundo: passar disso é o modelo se repetindo. Os que
        // não foram feitos só para transcrever podem gastar mais, em idiomas que conhecem pouco.
        const int limit = 24 + int(n / (SpeechCutter::kRate / (m_marked ? 12 : 25)));
        for (;;) {
            const nlohmann::json prompt = {{"prompt_string", m_talk.before + m_mark + m_talk.after + firm}, {"multimodal_data", {sound}}};
            const std::string out = m_server.complete(prompt, limit + (m_talk.stubborn() ? 512 : 0), {}, never, finished);
            if (!m_marked && m_talk.silence(out)) continue;
            if (!finished) return firm;
            return m_marked ? firm + out : plainSpeech(joined(firm, withoutThinking(out)), false);
        }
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

    bool         m_marked;   // Qwen3-ASR
    Server       m_server;
    Rules        m_rules;
    std::string  m_mark;     // onde entra o som
    Dialogue     m_talk;
    std::string  m_begun;   // o começo já certo da frase, como o modelo escreve (no Qwen3-ASR, com o idioma e a marca)
};

} // namespace dfiptv::subtitles
