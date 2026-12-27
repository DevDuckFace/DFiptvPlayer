#pragma once
// Versões mais novas do llama.cpp, direto do repositório oficial. Só a tradução as usa; a fala
// continua com a do pacote. Cada função devolve uma chave de kUpdateReasons, ou "" se deu certo.

#include "core/Http.h"
#include "core/RunHidden.h"
#include "core/Sha256.h"
#include "core/Util.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace dfiptv::subtitles {

struct LlamaRelease {
    std::string version, date, url, sha256;   // "b13729", "2026-12-27"
    uint64_t    bytes = 0;
};

inline constexpr const char* kLlamaReleases = "https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=30";

// "b13729" -> 13729; 0 = não é uma versão. O nome vira pasta, então só passa o que é exatamente isto.
inline int llamaNumber(const std::string& version) {
    if (version.size() < 2 || version.size() > 9 || version[0] != 'b' || version.find_first_not_of("0123456789", 1) != std::string::npos) return 0;
    return std::atoi(version.c_str() + 1);
}

// A mais nova da lista que tenha o .zip para este Windows e o SHA256 publicado. Não serve pedir a
// "latest" ao GitHub: as versões diárias saem como prévia, e a marcada como última nem traz o .zip.
inline LlamaRelease newestLlama(const std::string& list, bool official) {
    LlamaRelease best;
    const auto all = nlohmann::json::parse(list, nullptr, false);
    if (!all.is_array()) return best;
    const auto text = [](const nlohmann::json& o, const char* key) {
        const auto it = o.find(key);
        return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    for (const auto& r : all) {
        if (!r.is_object() || !r.contains("assets") || !r["assets"].is_array()) continue;
        const std::string version = text(r, "tag_name");
        if (llamaNumber(version) <= llamaNumber(best.version)) continue;
        for (const auto& a : r["assets"]) {
            if (!a.is_object() || text(a, "name") != "llama-" + version + "-bin-win-vulkan-x64.zip") continue;
            const std::string url = text(a, "browser_download_url"), digest = text(a, "digest");
            const auto size = a.find("size");
            const uint64_t bytes = size != a.end() && size->is_number_unsigned() ? size->get<uint64_t>() : 0;
            if (digest.size() != 71 || digest.rfind("sha256:", 0) != 0 || bytes < 1'000'000 || bytes > 500'000'000) continue;
            if (official && url.rfind("https://github.com/ggml-org/llama.cpp/releases/download/", 0) != 0) continue;
            best = {version, text(r, "published_at").substr(0, 10), url, digest.substr(7), bytes};
        }
    }
    return best;
}

inline std::string findLlama(const std::string& listUrl, const std::atomic<bool>& cancel, LlamaRelease& out) {
    http::Request ask;
    ask.url = listUrl.empty() ? kLlamaReleases : listUrl;
    ask.headers = {{"Accept", "application/vnd.github+json"}};
    ask.totalTimeoutMs = 30000;
    ask.maxBytes = 32u << 20;
    ask.cancel = &cancel;
    const auto answer = http::send(ask);
    if (!answer.ok()) return "subtitles.update.offline";
    out = newestLlama(answer.body, listUrl.empty());
    return out.version.empty() ? "subtitles.update.none" : "";
}

// Baixa, confere e extrai em <folder>\<versão>, que só ganha esse nome quando está inteira.
inline std::string installLlama(const LlamaRelease& r, const std::filesystem::path& folder, const std::atomic<bool>& cancel,
                                const std::function<void(uint64_t)>& progress) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::wstring name = util::widen(r.version);
    const fs::path zip = folder / (name + L".zip"), tmp = folder / (name + L".tmp"), dir = folder / name;
    fs::create_directories(folder, ec);
    struct Clean {   // nada pela metade fica para trás
        fs::path a, b;
        ~Clean() { std::error_code e; fs::remove(a, e); fs::remove_all(b, e); }
    } clean{zip, tmp};
    if (const auto space = fs::space(folder, ec); ec || space.available < r.bytes * 6) return "subtitles.update.disk";   // .zip e o extraído
    { std::ofstream probe(zip, std::ios::binary); if (!probe) return "subtitles.update.disk"; }

    uint64_t got = 0;
    const bool ok = http::download(r.url, util::narrow(zip.wstring()), {}, [&](uint64_t done, uint64_t) {
        progress(got = done);
        return done <= r.bytes;
    }, &cancel);
    const auto size = fs::file_size(zip, ec);
    if (!ok || got < r.bytes) return got > r.bytes ? "subtitles.update.corrupt" : "subtitles.update.offline";
    if (ec || size < got) return "subtitles.update.disk";
    Sha256 sha;
    std::ifstream in(zip, std::ios::binary);
    std::vector<char> buf(1 << 20);
    if (!sha.open()) return "subtitles.update.disk";
    while (in.read(buf.data(), std::streamsize(buf.size())) || in.gcount()) sha.update(buf.data(), size_t(in.gcount()));
    in.close();
    if (size != r.bytes || sha.finish() != r.sha256) return "subtitles.update.corrupt";

    fs::remove_all(tmp, ec);
    if (!fs::create_directories(tmp, ec)) return "subtitles.update.disk";
    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    // Caminhos relativos: o tar.exe não abre os que têm letras fora da página de código do Windows.
    if (runHidden(fs::path(sys) / L"tar.exe", L"-xf \"" + zip.filename().wstring() + L"\" -C \"" + tmp.filename().wstring() + L"\"", 120'000, folder) != 0)
        return "subtitles.update.disk";
    if (!fs::exists(tmp / L"llama-server.exe", ec)) return "subtitles.update.test";
    fs::remove_all(dir, ec);
    for (int i = 0; i < 20; ++i, Sleep(250)) {   // o antivírus pode segurar os arquivos por um instante
        fs::rename(tmp, dir, ec);
        if (!ec) return "";
    }
    return "subtitles.update.disk";
}

// Apaga desta pasta, que é só nossa, as versões que não são `keep`.
inline void removeOldLlama(const std::filesystem::path& folder, const std::string& keep) {
    namespace fs = std::filesystem;
    std::error_code ec, ignore;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = util::narrow(it->path().filename().wstring());
        const std::string version = name.substr(0, name.find('.'));
        if (llamaNumber(version) && name != keep) old.push_back(it->path());
    }
    for (const auto& p : old) fs::remove_all(p, ignore);
}

} // namespace dfiptv::subtitles
