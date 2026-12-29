#pragma once
// O que dá para saber de um .gguf só pelo começo do arquivo, sem abrir o modelo: se está inteiro, que
// nome tem e qual mmproj combina com ele. Se o modelo serve, quem diz é o llama.cpp ao abrir: nada
// aqui recusa por tipo, nome ou idioma. Um arquivo estragado nunca derruba quem lê.

#include "SubtitleService.h"

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace dfiptv::subtitles {

struct ModelFile {
    const char*              problem = "";   // chave de kModelReasons; "" = o começo do arquivo está bom
    uint64_t                 bytes = 0;
    std::string              name, architecture;
    uint64_t                 width = 0;          // dimensão do modelo, ou aquela para a qual o mmproj escreve
    bool                     asrText = false;    // o formato de conversa é o do Qwen3-ASR
    bool                     sound = false;      // mmproj: ouve; false = só imagem, ou não é um

    static ModelFile read(const std::filesystem::path& path) {
        ModelFile m;
        std::error_code ec;
        const uint64_t size = std::filesystem::is_regular_file(path, ec) ? std::filesystem::file_size(path, ec) : 0;
        m.bytes = size;
        Reader in{std::ifstream(path, std::ios::binary), size};
        if (ec || !m.bytes || !in.file) { m.problem = "subtitles.model.unreadable"; return m; }
        char magic[4]{};
        in.raw(magic, 4);
        const auto version = in.get<uint32_t>();
        const auto tensors = in.get<uint64_t>(), keys = in.get<uint64_t>();
        if (std::memcmp(magic, "GGUF", 4) || version < 2 || version > 3 || tensors > 1'000'000 || keys > 1'000'000) {
            m.problem = "subtitles.model.not_gguf";
            return m;
        }
        uint64_t parts = 1, align = 32;
        for (uint64_t i = 0; i < keys && in.ok; ++i) {
            const std::string key = in.text();
            const Value v = in.value(in.get<uint32_t>());
            if (key == "general.architecture") m.architecture = v.text;
            else if (key == "general.name") m.name = v.text;
            else if (key == "general.alignment") align = std::max<uint64_t>(1, v.number);
            else if (key == "clip.has_audio_encoder") m.sound = v.number != 0;
            else if (key == "clip.audio.projection_dim" || key == m.architecture + ".embedding_length") m.width = v.number;
            else if (key == "tokenizer.chat_template") m.asrText = v.text.find("<asr_text>") != std::string::npos;
            else if (key == "split.count") parts = v.number;
        }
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
        if (!in.ok || m.architecture.empty() || (!tensors && parts < 2) || (tensors && (in.at + align - 1) / align * align + last >= size)) { m.problem = "subtitles.model.not_gguf"; return m; }
        if (parts > 1) {   // dividido em vários arquivos: aponta-se o primeiro, e o llama.cpp acha os outros
            const auto all = partsOf(path);
            m.bytes = 0;
            for (const auto& p : all) { const auto one = std::filesystem::file_size(p, ec); m.bytes += ec ? 0 : one; if (ec) m.problem = "subtitles.model.not_gguf"; }
        }
        return m;
    }

    // Os arquivos de um modelo: "nome-00001-of-00003.gguf" e os seguintes, ou só ele mesmo.
    static std::vector<std::filesystem::path> partsOf(const std::filesystem::path& path) {
        const std::wstring name = path.filename().wstring();
        constexpr size_t kTail = 20;   // "-00001-of-00003.gguf"
        unsigned part = 0, count = 0;
        if (name.size() <= kTail || swscanf_s(name.c_str() + name.size() - kTail, L"-%5u-of-%5u.", &part, &count) != 2 || part != 1 || count < 2 || count > 999) return {path};
        std::vector<std::filesystem::path> all;
        for (unsigned i = 1; i <= count; ++i) {
            wchar_t tail[32];
            swprintf_s(tail, L"-%05u-of-%05u", i, count);
            all.push_back(path.parent_path() / (name.substr(0, name.size() - kTail) + tail + path.extension().wstring()));
        }
        return all;
    }

    bool speech() const { return architecture == "asr"; }   // do NeMo-Speech.cpp, que ouve sozinho
    bool companion() const { return architecture == "clip"; }
    // Vai para o llama-server. Para ouvir, quase todos usam um mmproj; alguns ouvem sozinhos.
    bool onLlama() const { return !architecture.empty() && !speech(); }
    // Um mmproj achado na pasta parece ser deste modelo?
    bool matches(const ModelFile& mmproj) const { return !*mmproj.problem && mmproj.companion() && mmproj.sound && mmproj.width == width; }

    // Por que o arquivo não pode nem ser tentado: chave de kModelReasons, ou "".
    std::string unfit() const { return *problem ? problem : companion() ? "subtitles.model.is_companion" : ""; }

    // O mmproj que combina, na pasta do modelo; vazio = nenhum. O nome só escolhe quais abrir, e em que
    // ordem: o mais parecido com o do modelo; entre iguais, o menor, que ocupa menos a placa.
    std::filesystem::path findCompanion(const std::filesystem::path& model) const {
        const auto lower = [](std::wstring s) { for (wchar_t& c : s) c = wchar_t(std::towlower(c)); return s; };
        std::error_code ec;
        struct Found { std::filesystem::path path; size_t alike; uint64_t bytes; };
        std::vector<Found> found;
        const std::wstring mine = lower(model.stem().wstring());
        for (std::filesystem::directory_iterator it(model.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
            std::wstring title = lower(it->path().filename().wstring());
            const size_t mark = title.find(L"mmproj");
            if (mark == std::wstring::npos || lower(it->path().extension().wstring()) != L".gguf") continue;
            if (mark == 0) title.erase(0, title.find_first_not_of(L"-_.", 6));   // "mmproj-<modelo>.gguf"; o outro jeito é "<modelo>.mmproj-Q8_0.gguf"
            const size_t alike = size_t(std::mismatch(mine.begin(), mine.end(), title.begin(), title.end()).first - mine.begin());
            std::error_code e;
            found.push_back({it->path(), alike, std::filesystem::file_size(it->path(), e)});
        }
        std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.alike != b.alike ? a.alike > b.alike : a.bytes < b.bytes; });
        for (const auto& f : found) if (matches(read(f.path))) return f.path;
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
