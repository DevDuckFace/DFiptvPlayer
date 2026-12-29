#pragma once
// O que dá para saber de um .gguf só pelo começo do arquivo, sem abrir o modelo: se serve para
// traduzir ou para ouvir, e que idiomas informa. Um arquivo estragado nunca derruba quem lê.

#include "SubtitleService.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace dfiptv::subtitles {

struct ModelFile {
    const char*              problem = "";   // chave de kModelReasons; "" = o começo do arquivo está bom
    uint64_t                 bytes = 0;
    std::string              name, architecture, chatTemplate, speechHead;
    bool                     live = false;       // fala: guarda o contexto entre um pedaço e outro
    std::vector<std::string> languages;          // "pt", "en"...; vazio = não informa
    uint64_t                 width = 0;          // dimensão do modelo, ou aquela para a qual o mmproj escreve
    std::string              soundType;          // mmproj: como ele ouve ("qwen3a"); "" = só imagem, ou não é um

    static ModelFile read(const std::filesystem::path& path) {
        ModelFile m;
        std::error_code ec;
        m.bytes = std::filesystem::is_regular_file(path, ec) ? std::filesystem::file_size(path, ec) : 0;
        Reader in{std::ifstream(path, std::ios::binary), m.bytes};
        if (ec || !m.bytes || !in.file) { m.problem = "subtitles.model.unreadable"; return m; }
        char magic[4]{};
        in.raw(magic, 4);
        if (!std::memcmp(magic, "lmgg", 4)) { m.problem = "subtitles.model.not_gguf"; m.architecture = "whisper"; return m; }   // o formato antigo do whisper.cpp
        const auto version = in.get<uint32_t>();
        const auto tensors = in.get<uint64_t>(), keys = in.get<uint64_t>();
        if (std::memcmp(magic, "GGUF", 4) || version < 2 || version > 3 || !tensors || tensors > 1'000'000 || keys > 1'000'000) {
            m.problem = "subtitles.model.not_gguf";
            return m;
        }
        uint64_t parts = 1, align = 32;
        bool prompts = false, sound = false;
        std::string soundType;
        for (uint64_t i = 0; i < keys && in.ok; ++i) {
            const std::string key = in.text();
            const Value v = in.value(in.get<uint32_t>());
            if (key == "general.architecture") m.architecture = v.text;
            else if (key == "general.name") m.name = v.text;
            else if (key == "general.languages") m.languages = v.list;
            else if (key == "general.alignment") align = std::max<uint64_t>(1, v.number);
            else if (key == "clip.has_audio_encoder") sound = v.number != 0;
            else if (key == "clip.audio.projector_type" || (key == "clip.projector_type" && soundType.empty())) soundType = v.text;
            else if (key == "clip.audio.projection_dim" || key == m.architecture + ".embedding_length") m.width = v.number;
            else if (key == "tokenizer.chat_template") m.chatTemplate = v.text;
            else if (key == "split.count") parts = v.number;
            else if (key == "asr.head_type") m.speechHead = v.text;
            else if (key == "asr.encoder.cache_supported") m.live = v.number != 0;
            else if (key == "asr.rnnt.prompt_dictionary") { prompts = true; if (m.languages.empty()) m.languages = v.list; }
        }
        if (sound) m.soundType = soundType;
        // Onde começa a última parte do modelo: se for além do fim, o arquivo chegou pela metade.
        uint64_t last = 0;
        for (uint64_t i = 0; i < tensors && in.ok; ++i) {
            in.text();
            const auto dims = in.get<uint32_t>();
            if (dims > 8) in.ok = false;
            for (uint32_t d = 0; d < dims && in.ok; ++d) in.get<uint64_t>();
            in.get<uint32_t>();
            last = std::max(last, in.get<uint64_t>());
        }
        if (!in.ok || m.architecture.empty() || (in.at + align - 1) / align * align + last >= m.bytes) { m.problem = "subtitles.model.not_gguf"; return m; }
        if (parts > 1) m.problem = "subtitles.model.split";
        if (m.speech() && !prompts && m.languages.empty()) m.languages = {"en"};   // sem escolha de idioma, é o modelo só de inglês
        if (m.languages.empty()) {   // os que não informam no arquivo, mas publicam a lista
            std::string who = m.architecture + " " + m.name;
            std::transform(who.begin(), who.end(), who.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
            if (m.chunkSpeech()) m.languages = {"pt", "en", "es", "fr", "de", "it", "tr", "ru", "zh"};
            else if (who.find("hunyuan") != std::string::npos || who.find("hy-mt") != std::string::npos) m.languages = {"pt", "en", "es", "fr", "de", "it", "tr", "ru", "zh"};
            else if (who.find("plamo") != std::string::npos) m.languages = {"en", "es", "fr", "de", "it", "ru", "zh"};
        }
        for (auto& l : m.languages) {   // "pt-BR", "Portuguese"... viram "pt"
            std::transform(l.begin(), l.end(), l.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
            static const std::map<std::string, std::string> names = {{"portuguese", "pt"}, {"english", "en"}, {"spanish", "es"}, {"french", "fr"},
                {"german", "de"}, {"italian", "it"}, {"turkish", "tr"}, {"russian", "ru"}, {"chinese", "zh"}, {"por", "pt"}, {"eng", "en"}, {"spa", "es"},
                {"fra", "fr"}, {"deu", "de"}, {"ita", "it"}, {"tur", "tr"}, {"rus", "ru"}, {"zho", "zh"}};
            if (const auto it = names.find(l); it != names.end()) l = it->second;
            else l = l.substr(0, l.find_first_of("-_:"));
        }
        return m;
    }

    bool speech() const { return architecture == "asr"; }   // do NeMo-Speech.cpp
    // Qwen3-ASR para o llama.cpp: transcreve trechos e precisa do mmproj, que é quem ouve.
    bool chunkSpeech() const { return architecture == "qwen3vl" && chatTemplate.find("<asr_text>") != std::string::npos; }
    bool companion() const { return architecture == "clip"; }
    bool matches(const ModelFile& mmproj) const {
        return chunkSpeech() && !*mmproj.problem && mmproj.companion() && mmproj.soundType == "qwen3a" && width && mmproj.width == width;
    }
    // Fala que o app não usa, pelo tipo que o arquivo declara.
    bool otherSpeech() const {
        for (const char* known : {"whisper", "parakeet", "canary", "moonshine", "voxtral", "sensevoice", "paraformer", "wav2vec", "asr"})
            if (architecture.find(known) != std::string::npos) return !speech();
        return false;
    }

    // Serve para isto? Chave de kModelReasons, ou "".
    std::string unfit(ModelKind kind) const {
        if (kind == ModelKind::Speech && architecture == "whisper") return "subtitles.model.other_speech";
        if (*problem) return problem;
        if (companion()) return "subtitles.model.is_companion";
        if (kind == ModelKind::Speech && chunkSpeech()) return "";
        if (kind == ModelKind::Speech && architecture.find("qwen3") == 0 && otherSpeech()) return "subtitles.model.other_program";
        if (kind == ModelKind::Speech && otherSpeech()) return "subtitles.model.other_speech";
        if (kind == ModelKind::Speech) return !speech() ? "subtitles.model.not_speech" : speechHead != "rnnt" || !live ? "subtitles.model.not_live" : "";
        return speech() || chunkSpeech() || otherSpeech() ? "subtitles.model.is_speech" : chatTemplate.empty() ? "subtitles.model.no_chat" : "";
    }
    // O que avisar sobre traduzir para `language`; "" = nada.
    std::string languageWarning(const std::string& language) const {
        if (languages.empty()) return "subtitles.model.warn_unknown";
        return std::find(languages.begin(), languages.end(), language) == languages.end() ? "subtitles.model.warn_language" : "";
    }

    // O mmproj que combina, na pasta do modelo; vazio = nenhum. O nome só escolhe quais abrir.
    std::filesystem::path findCompanion(const std::filesystem::path& model) const {
        std::error_code ec;
        std::vector<std::filesystem::path> found;
        for (std::filesystem::directory_iterator it(model.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
            const std::wstring fileName = it->path().filename().wstring();
            if (_wcsnicmp(fileName.c_str(), L"mmproj", 6) == 0 && _wcsicmp(it->path().extension().c_str(), L".gguf") == 0) found.push_back(it->path());
        }
        // Entre vários, o do mesmo nome; senão, o menor, que ocupa menos a placa.
        const std::wstring same = L"mmproj-" + model.filename().wstring();
        std::sort(found.begin(), found.end(), [&](const auto& a, const auto& b) {
            const bool x = _wcsicmp(a.filename().c_str(), same.c_str()) == 0, y = _wcsicmp(b.filename().c_str(), same.c_str()) == 0;
            std::error_code e;
            return x != y ? x : std::filesystem::file_size(a, e) < std::filesystem::file_size(b, e);
        });
        for (const auto& f : found) if (matches(read(f))) return f;
        return {};
    }

private:
    struct Value { std::string text; uint64_t number = 0; std::vector<std::string> list; };
    struct Reader {
        std::ifstream file;
        uint64_t      size = 0, at = 0;
        bool          ok = true;

        bool raw(void* to, uint64_t n) {
            if (!ok || n > size - at || !file.read(static_cast<char*>(to), std::streamsize(n))) return ok = false;
            at += n;
            return true;
        }
        void skip(uint64_t n) {
            if (!ok || n > size - at || !file.seekg(std::streamoff(n), std::ios::cur)) { ok = false; return; }
            at += n;
        }
        template <class T> T get() { T v{}; raw(&v, sizeof v); return v; }
        std::string text() {
            const auto n = get<uint64_t>();
            if (!ok || n > size - at || n > (16u << 20)) { ok = false; return {}; }
            std::string s(size_t(n), '\0');
            raw(s.data(), n);
            return s;
        }
        Value value(uint32_t type) {
            static constexpr int kBytes[] = {1, 1, 2, 2, 4, 4, 4, 1, 0, 0, 8, 8, 8};   // 8 = texto, 9 = lista
            Value v;
            if (type == 8) v.text = text();
            else if (type == 9) {
                const auto each = get<uint32_t>();
                const auto n = get<uint64_t>();
                if (each == 8) for (uint64_t i = 0; i < n && ok; ++i) { auto s = text(); if (i < 512) v.list.push_back(std::move(s)); }
                else if (each < 13 && kBytes[each] && n <= size / uint64_t(kBytes[each])) skip(n * uint64_t(kBytes[each]));
                else ok = false;
            } else if (type < 13) raw(&v.number, uint64_t(kBytes[type]));
            else ok = false;
            return v;
        }
    };
};

} // namespace dfiptv::subtitles
