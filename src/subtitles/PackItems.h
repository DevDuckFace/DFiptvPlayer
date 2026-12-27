#pragma once
// O pacote da legenda automática: o que é, de onde vem e onde fica.
// Quem baixa é o instalador (installer/src/SubtitlePack); o app só pergunta se está lá.
// Trocar qualquer versão: mude id, url, sha256 e size juntos (o instalador baixa só o que mudou e
// apaga o antigo) e confira as licenças em licenses\.
// SHA256 e tamanhos: os publicados pelo Hugging Face (LFS) e pelo GitHub (digest).

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifdef DFIPTV_SETUP_TEST
#include <fstream>
#include <sstream>
#endif

namespace dfiptv::subtitles {

struct PackItem {
    std::string   id;              // vira nome de pasta; muda junto com a versão. Só ASCII
    std::string   file;            // nome do arquivo dentro da pasta (sem uso nos .zip). Só ASCII
    std::string   url;             // https, com versão ou revisão fixa
    std::string   sha256;          // hexadecimal minúsculo
    std::uint64_t size     = 0;
    bool          zip      = false;
    std::uint64_t unpacked = 0;    // espaço depois de extrair (.zip)
    std::string   keep;            // .zip: argumentos do tar.exe que escolhem o que extrair; vazio = tudo
};

inline constexpr const char* kAsrModelId      = "nemotron-3.5-asr-q8-ea30d66d";
inline constexpr const char* kTranslateId     = "hy-mt3-1.8b-q4-02969629";
inline constexpr const char* kAsrRuntimeId    = "nemo-speech-0.4.0-vulkan";
inline constexpr const char* kLlamaRuntimeId  = "llama-b13723-vulkan-2";

inline std::vector<PackItem> packItems() {
#ifdef DFIPTV_SETUP_TEST   // só no instalador de teste: "id|arquivo|url|sha256|tamanho|zip|extraído|keep" por linha
    std::vector<PackItem> items;
    std::ifstream in(_wgetenv(L"DFIPTV_TEST_ITEMS") ? _wgetenv(L"DFIPTV_TEST_ITEMS") : L"");
    for (std::string line; std::getline(in, line);) {
        std::istringstream row(line);
        std::string f[8];
        for (auto& v : f) std::getline(row, v, '|');
        if (!f[6].empty()) items.push_back({f[0], f[1], f[2], f[3], std::stoull(f[4]), f[5] == "1", std::stoull(f[6]), f[7]});
    }
    return items;
#else
    return {
        {kAsrRuntimeId, "",
         "https://github.com/NVIDIA/NeMo-Speech.cpp/releases/download/v0.4.0/nemo-speech-0.4.0-windows-x86_64-vulkan.zip",
         "b235e28dfb9b004e5211c7cdcc666497b7cdfe33f80d301e2a008917e0351ec0", 21832854, true, 12ull << 20,
         // Sem as ggml*.dll e a llama.dll daqui: exigem AVX2. O módulo de fala usa as do llama.cpp.
         "--strip-components 2 */bin/nemo_speech_asr.dll */bin/nemo_speech_asr_c-3.dll */bin/nemo_speech_speechlm.dll "
         "*/bin/msvcp140*.dll */bin/vcruntime140*.dll */bin/vcomp140.dll */bin/concrt140.dll"},
        {kLlamaRuntimeId, "",
         "https://github.com/ggml-org/llama.cpp/releases/download/b13723/llama-b13723-bin-win-vulkan-x64.zip",
         "739307e99597efa807d3690d4a3ead65d5a2239006b55f6073b507b4a58776a0", 31191811, true, 70ull << 20,
         "ggml.dll ggml-base.dll ggml-vulkan.dll ggml-cpu-*.dll llama.dll llama-server.exe llama-server-impl.dll llama-common.dll mtmd.dll libomp.dll LICENSE-LLVM-OpenMP"},
        {kAsrModelId, "nemotron-3.5-asr-streaming-0.6b.q8_0.gguf",
         "https://huggingface.co/nvidia/nemotron-3.5-asr-streaming-0.6b/resolve/"
         "ea30d66debe3740a08b573244286791d423d6b3e/nemotron-3.5-asr-streaming-0.6b.q8_0.gguf",
         "3fc991d3badad7277c11030a7519832cddaf2057aafed6d4b25147e953a070b1", 742090464},
        {kTranslateId, "Hy-MT3-1.8B-Q4_K_M.gguf",
         "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF/resolve/"
         "02969629feae5b30a9c084179517a5de188f8862/Hy-MT3-1.8B-Q4_K_M.gguf",
         "bae6e591103654ff43ef0de7d1492f6e6df1f955505f6bb2cc52e86fc399a942", 1348432160},
    };
#endif
}

// <pasta do app>\legendas\<id>. A pasta só ganha esse nome depois de conferida por inteiro.
inline std::filesystem::path packDir(const std::filesystem::path& appDir) { return appDir / L"legendas"; }
inline std::filesystem::path itemDir(const std::filesystem::path& appDir, const std::string& id) { return packDir(appDir) / id; }

inline bool itemReady(const std::filesystem::path& appDir, const PackItem& item) {
    std::error_code ec;
    const auto dir = itemDir(appDir, item.id);
    return item.zip ? std::filesystem::is_directory(dir, ec) : std::filesystem::file_size(dir / item.file, ec) == item.size;
}

// O pacote inteiro está instalado? Toca o disco: não chame a cada quadro.
inline bool packReady(const std::filesystem::path& appDir) {
    for (const auto& item : packItems())
        if (!itemReady(appDir, item)) return false;
    return true;
}

} // namespace dfiptv::subtitles
