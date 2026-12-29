#pragma once
// Baixa o TinyASR: o programa, dos lançamentos do app, e os modelos, do Hugging Face. Só entra o que
// tem o tamanho e o SHA256 da tabela (TinyPacks.h). Um download interrompido continua de onde parou.
// Cada função devolve uma chave de kTinyReasons, ou "" se deu certo.

#include "TinyPacks.h"
#include "core/Http.h"
#include "core/RunHidden.h"
#include "core/Sha256.h"
#include "core/Util.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace dfiptv::subtitles {

// Descompacta um .gz inteiro da memória (RFC 1951 e 1952). false = não é um .gz válido.
class Gunzip {
public:
    static bool run(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
        Gunzip z(in, out);
        return z.all();
    }

private:
    Gunzip(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) : m_in(in), m_out(out) {}

    struct Codes { uint16_t count[16]{}, symbol[288]{}; };
    static void build(Codes& c, const uint8_t* lengths, int n) {
        c = {};
        for (int i = 0; i < n; ++i) ++c.count[lengths[i]];
        c.count[0] = 0;
        uint16_t at[16]{};
        for (int i = 1; i < 15; ++i) at[i + 1] = uint16_t(at[i] + c.count[i]);
        for (int i = 0; i < n; ++i) if (lengths[i]) c.symbol[at[lengths[i]]++] = uint16_t(i);
    }
    int bits(int n) {
        while (m_have < n) {
            if (m_at >= m_in.size()) { m_bad = true; return 0; }
            m_bits |= uint32_t(m_in[m_at++]) << m_have;
            m_have += 8;
        }
        const int v = int(m_bits & ((1u << n) - 1));
        m_bits >>= n;
        m_have -= n;
        return v;
    }
    int symbol(const Codes& c) {
        int code = 0, first = 0, index = 0;
        for (int n = 1; n < 16; ++n) {
            code |= bits(1);
            const int count = c.count[n];
            if (code - count < first) return c.symbol[index + code - first];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        m_bad = true;
        return 0;
    }
    bool block(const Codes& literals, const Codes& distances) {
        static constexpr uint16_t kLength[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr uint8_t kLengthBits[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr uint16_t kFar[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr uint8_t kFarBits[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            const int s = symbol(literals);
            if (m_bad || m_out.size() > m_limit) return false;
            if (s < 256) { m_out.push_back(uint8_t(s)); continue; }
            if (s == 256) return true;
            if (s > 285) return false;
            const int length = kLength[s - 257] + bits(kLengthBits[s - 257]);
            const int d = symbol(distances);
            if (m_bad || d > 29) return false;
            const size_t back = size_t(kFar[d]) + size_t(bits(kFarBits[d]));
            if (m_bad || back > m_out.size()) return false;
            for (int i = 0; i < length; ++i) m_out.push_back(m_out[m_out.size() - back]);
        }
    }
    bool all() {
        if (m_in.size() < 18 || m_in[0] != 0x1f || m_in[1] != 0x8b || m_in[2] != 8) return false;
        const uint8_t flags = m_in[3];
        m_at = 10;
        if (flags & 4) m_at += 2 + size_t(m_in[10]) + size_t(m_in[11]) * 256;
        for (const int f : {8, 16})   // nome e comentário
            if (flags & f) { while (m_at < m_in.size() && m_in[m_at]) ++m_at; ++m_at; }
        if (flags & 2) m_at += 2;
        const uint8_t* end = m_in.data() + m_in.size() - 4;
        m_limit = size_t(end[0]) | size_t(end[1]) << 8 | size_t(end[2]) << 16 | size_t(end[3]) << 24;   // o tamanho final
        if (m_limit > (1u << 30)) return false;
        m_out.clear();
        m_out.reserve(m_limit);
        for (bool last = false; !last;) {
            last = bits(1) != 0;
            const int type = bits(2);
            Codes literals, distances;
            uint8_t lengths[320]{};
            if (type == 0) {
                m_bits = 0;
                m_have = 0;
                if (m_bad || m_in.size() - std::min(m_at, m_in.size()) < 4) return false;
                const size_t n = size_t(m_in[m_at]) | size_t(m_in[m_at + 1]) << 8;
                m_at += 4;
                if (m_in.size() - m_at < n) return false;
                m_out.insert(m_out.end(), m_in.begin() + ptrdiff_t(m_at), m_in.begin() + ptrdiff_t(m_at + n));
                m_at += n;
                continue;
            }
            if (type == 1) {
                for (int i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                build(literals, lengths, 288);
                std::fill(lengths, lengths + 30, uint8_t(5));
                build(distances, lengths, 30);
            } else if (type == 2) {
                static constexpr uint8_t kOrder[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                const int nl = bits(5) + 257, nd = bits(5) + 1, nc = bits(4) + 4;
                if (nl > 286 || nd > 30) return false;
                for (int i = 0; i < nc; ++i) lengths[kOrder[i]] = uint8_t(bits(3));
                build(literals, lengths, 19);
                std::fill(lengths, lengths + 320, uint8_t(0));
                for (int i = 0; i < nl + nd;) {
                    const int s = symbol(literals);
                    if (m_bad) return false;
                    if (s < 16) { lengths[i++] = uint8_t(s); continue; }
                    if (s == 16 && !i) return false;
                    const uint8_t v = s == 16 ? lengths[i - 1] : uint8_t(0);
                    int n = s == 16 ? 3 + bits(2) : s == 17 ? 3 + bits(3) : 11 + bits(7);
                    if (i + n > nl + nd) return false;
                    while (n--) lengths[i++] = v;
                }
                build(literals, lengths, nl);
                build(distances, lengths + nl, nd);
            } else return false;
            if (!block(literals, distances)) return false;
        }
        return !m_bad && m_out.size() == m_limit;
    }

    const std::vector<uint8_t>& m_in;
    std::vector<uint8_t>&       m_out;
    size_t   m_at = 0, m_limit = 0;
    uint32_t m_bits = 0;
    int      m_have = 0;
    bool     m_bad = false;
};

inline std::string sha256Of(const std::filesystem::path& file) {
    Sha256 sha;
    std::ifstream in(file, std::ios::binary);
    std::vector<char> buf(1 << 20);
    if (!in || !sha.open()) return {};
    while (in.read(buf.data(), std::streamsize(buf.size())) || in.gcount()) sha.update(buf.data(), size_t(in.gcount()));
    return sha.finish();
}

// Traz `url` para `part`, continuando o que já houver nele. No cancelamento e na queda da rede, o que
// veio fica para a próxima vez.
inline std::string fetchTiny(const std::string& url, const std::filesystem::path& part, uint64_t bytes, const std::string& sha256,
                             const std::atomic<bool>& cancel, const std::function<void(uint64_t)>& progress) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(part.parent_path(), ec);
    fs::path more = part;
    more += L"2";
    const auto have = [&] { std::error_code e; const auto n = fs::file_size(part, e); return e ? uint64_t(0) : uint64_t(n); };
    if (have() > bytes) fs::remove(part, ec);
    for (int stuck = 0; have() < bytes && !cancel;) {
        const uint64_t before = have();
        { std::ofstream probe(more, std::ios::binary); if (!probe) return "subtitles.tiny.disk"; }
        uint64_t got = 0, total = 0;
        http::Headers headers;
        if (before) headers["Range"] = "bytes=" + std::to_string(before) + "-";
        http::download(url, util::narrow(more.wstring()), headers, [&](uint64_t done, uint64_t all) {
            got = done;
            total = all;
            const bool rest = before && all == bytes - before;
            progress(std::min(bytes, (rest ? before : 0) + done));
            return done <= bytes && (!all || rest || all == bytes);
        }, &cancel);
        if ((total && total != bytes && total != bytes - before) || got > bytes) {   // não é o arquivo da tabela
            fs::remove(more, ec);
            fs::remove(part, ec);
            return "subtitles.tiny.corrupt";
        }
        const auto size = fs::file_size(more, ec);
        if (ec || size < got) { fs::remove(more, ec); return "subtitles.tiny.disk"; }
        if (before && total == bytes - before) {
            bool ok = true;
            if (size) {
                std::ifstream in(more, std::ios::binary);
                std::ofstream out(part, std::ios::binary | std::ios::app);
                ok = bool(out << in.rdbuf()) && out.flush();
            }
            fs::remove(more, ec);
            if (!ok) return "subtitles.tiny.disk";
        } else if (size > before) {   // o servidor mandou desde o começo
            fs::rename(more, part, ec);
            if (ec) return "subtitles.tiny.disk";
        } else fs::remove(more, ec);
        stuck = have() > before ? 0 : stuck + 1;
        if (stuck >= 3) return "subtitles.tiny.offline";
        for (int i = 0; have() < bytes && i < 10 && !cancel; ++i) Sleep(100);
    }
    if (cancel) return "subtitles.tiny.offline";
    progress(bytes);
    if (sha256Of(part) == sha256) return "";
    fs::remove(part, ec);
    return "subtitles.tiny.corrupt";
}

// `to` só ganha esse nome quando está inteiro.
inline std::string installTinyModel(const std::filesystem::path& gz, const std::filesystem::path& to) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<uint8_t> in, out;
    {
        std::ifstream f(gz, std::ios::binary);
        in.resize(size_t(fs::file_size(gz, ec)));
        if (ec || !f.read(reinterpret_cast<char*>(in.data()), std::streamsize(in.size()))) return "subtitles.tiny.disk";
    }
    if (!Gunzip::run(in, out)) { fs::remove(gz, ec); return "subtitles.tiny.corrupt"; }
    fs::path tmp = to;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size())) || !f.flush()) { f.close(); fs::remove(tmp, ec); return "subtitles.tiny.disk"; }
    }
    fs::rename(tmp, to, ec);
    if (ec) { fs::remove(tmp, ec); return "subtitles.tiny.disk"; }
    fs::remove(gz, ec);
    return "";
}

// Onde está o .zip do programa, na lista de lançamentos do app. Vale pelo nome, em qualquer versão:
// ele não muda junto com o app. O tamanho e o SHA256 são conferidos depois, com os da tabela.
inline std::string tinyZipUrl(const std::string& list, bool official) {
    const auto all = nlohmann::json::parse(list, nullptr, false);
    if (!all.is_array()) return {};
    for (const auto& r : all) {
        if (!r.is_object() || !r.contains("assets") || !r["assets"].is_array()) continue;
        for (const auto& a : r["assets"]) {
            if (!a.is_object() || !a.contains("name") || a["name"] != kTinyZip || !a.contains("browser_download_url") || !a["browser_download_url"].is_string()) continue;
            const auto url = a["browser_download_url"].get<std::string>();
            if (!official || url.rfind("https://github.com/DevDuckFace/DFiptvPlayer/releases/download/", 0) == 0) return url;
        }
    }
    return {};
}
inline std::string findTinyZip(const std::string& listUrl, const std::atomic<bool>& cancel, std::string& url) {
    http::Request ask;
    ask.url = listUrl.empty() ? kTinyReleases : listUrl;
    ask.headers = {{"Accept", "application/vnd.github+json"}};
    ask.totalTimeoutMs = 30000;
    ask.maxBytes = 32u << 20;
    ask.cancel = &cancel;
    const auto answer = http::send(ask);
    if (!answer.ok()) return "subtitles.tiny.offline";
    url = tinyZipUrl(answer.body, listUrl.empty());
    return url.empty() ? "subtitles.tiny.not_published" : "";
}

// Extrai o programa em <folder>\1.
inline std::string installTinyProgram(const std::filesystem::path& zip, const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path tmp = folder / L"1.tmp", dir = folder / L"1";
    fs::remove_all(tmp, ec);
    if (!fs::create_directories(tmp, ec)) return "subtitles.tiny.disk";
    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    // Caminhos relativos: o tar.exe não abre os que têm letras fora da página de código do Windows.
    const int code = runHidden(fs::path(sys) / L"tar.exe", L"-xf \"" + zip.filename().wstring() + L"\" -C 1.tmp", 60'000, folder);
    if (code != 0 || !fs::exists(tmp / L"dfiptv-tinyasr.exe", ec)) { fs::remove_all(tmp, ec); return "subtitles.tiny.disk"; }
    fs::remove_all(dir, ec);
    for (int i = 0; i < 20; ++i, Sleep(250)) {   // o antivírus pode segurar os arquivos por um instante
        fs::rename(tmp, dir, ec);
        if (!ec) { fs::remove(zip, ec); return ""; }
    }
    fs::remove_all(tmp, ec);
    return "subtitles.tiny.disk";
}

} // namespace dfiptv::subtitles
