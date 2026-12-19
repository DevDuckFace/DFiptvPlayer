#include "parser/M3uParser.h"
#include "core/Http.h"
#include "core/Log.h"
#include "core/Util.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>

namespace dfiptv::parser {
namespace {

using models::Channel;
using models::ChannelType;

// FNV-1a 64 bits: estável entre execuções (std::hash não é).
std::string stableHash(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

struct ExtInf {
    std::map<std::string, std::string> attrs; // chaves em minúsculas
    std::string name;                         // texto após a vírgula final
    std::string attr(const char* key) const {
        auto it = attrs.find(key);
        return it == attrs.end() ? std::string() : it->second;
    }
};

// Lê o corpo de #EXTINF: "<duração> chave=\"valor\" chave2=valor2,Nome".
// Vírgulas dentro de aspas não encerram o bloco de atributos.
ExtInf parseExtInf(const std::string& s) {
    ExtInf r;
    const size_t n = s.size();
    size_t i = 0;
    while (i < n && s[i] != ' ' && s[i] != '\t' && s[i] != ',') ++i; // duração
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i >= n) break;
        if (s[i] == ',') {
            r.name = util::trim(s.substr(i + 1));
            break;
        }
        const size_t ks = i;
        while (i < n && s[i] != '=' && s[i] != ' ' && s[i] != '\t' && s[i] != ',') ++i;
        std::string key = util::lower(s.substr(ks, i - ks));
        if (i >= n || s[i] != '=') continue; // token sem valor: ignora
        ++i;                                 // '='
        std::string val;
        if (i < n && s[i] == '"') {
            ++i;
            const size_t vs = i;
            while (i < n && s[i] != '"') ++i;
            val = s.substr(vs, i - vs);
            if (i < n) ++i; // aspa de fechamento
        } else {
            const size_t vs = i;
            while (i < n && s[i] != ' ' && s[i] != '\t' && s[i] != ',') ++i;
            val = s.substr(vs, i - vs);
        }
        if (!key.empty()) r.attrs[key] = val;
    }
    return r;
}

// Aceita URL com esquema, caminho UNC/absoluto ou arquivo de mídia conhecido.
bool looksLikeLocation(const std::string& line) {
    if (line.find("://") != std::string::npos) return true;
    if (util::startsWith(line, "\\\\") || util::startsWith(line, "/")) return true;
    if (line.size() >= 3 && line[1] == ':' && (line[2] == '\\' || line[2] == '/')) return true;
    std::string path = line.substr(0, line.find_first_of("?#"));
    static const char* kExt[] = {".m3u", ".m3u8", ".ts", ".mp4", ".mkv", ".mpg", ".mpeg",
                                 ".avi", ".mpd", ".mp3", ".aac"};
    std::string low = util::lower(path);
    for (const char* e : kExt) if (util::endsWith(low, e)) return true;
    return false;
}

// Heurística de rádio: "radio"/"rádio" no grupo ou nome; áudio puro pela extensão.
ChannelType classify(const Channel& c, bool radioAttr) {
    if (radioAttr) return ChannelType::Radio;
    return parser::guessType(c);
}

} // namespace

models::ChannelType guessType(const models::Channel& channel) {
    // "rádio" em UTF-8: 'a' acentuado = C3 A1 (minúsculo) / C3 81 (maiúsculo, após lower ASCII).
    const std::string hay = util::lower(channel.group + " " + channel.name);
    if (hay.find("radio") != std::string::npos ||
        hay.find("r\xC3\xA1" "dio") != std::string::npos ||
        hay.find("r\xC3\x81" "dio") != std::string::npos)
        return ChannelType::Radio;

    std::string path = util::lower(channel.url.substr(0, channel.url.find_first_of("?#")));
    if (util::endsWith(path, ".aac") || util::endsWith(path, ".mp3"))
        return ChannelType::Radio;

    return ChannelType::Tv;
}

ParseResult parseM3u(const std::string& content, const std::string& playlistId) {
    ParseResult r;
    std::string text = content;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        text.erase(0, 3); // BOM UTF-8

    // Estado pendente: vale para a próxima URL e é zerado depois dela.
    bool haveInfo = false;
    ExtInf info;
    std::string groupFallback; // #EXTGRP
    std::string userAgent;     // #EXTVLCOPT:http-user-agent
    std::string referrer;      // #EXTVLCOPT:http-referrer

    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = util::trim(text.substr(pos, eol - pos));
        pos = eol + 1;
        if (line.empty()) continue;

        if (line[0] == '#') {
            if (util::startsWith(line, "#EXTINF:")) {
                info = parseExtInf(line.substr(8));
                haveInfo = true;
            } else if (util::startsWith(line, "#EXTGRP:")) {
                groupFallback = util::trim(line.substr(8));
            } else if (util::startsWith(line, "#EXTVLCOPT:")) {
                const std::string opt = line.substr(11);
                const size_t eq = opt.find('=');
                if (eq != std::string::npos) {
                    const std::string key = util::lower(util::trim(opt.substr(0, eq)));
                    const std::string val = util::trim(opt.substr(eq + 1));
                    if (key == "http-user-agent") userAgent = val;
                    else if (key == "http-referrer") referrer = val;
                }
            }
            continue; // #EXTM3U e demais diretivas são ignoradas
        }

        if (!looksLikeLocation(line)) continue;

        Channel c;
        c.url = line;
        c.playlistId = playlistId;
        if (haveInfo) {
            c.name = info.name;
            c.logo = info.attr("tvg-logo");
            c.tvgId = info.attr("tvg-id");
            c.group = info.attr("group-title");
            if (c.name.empty()) c.name = info.attr("tvg-name");
        }
        if (c.group.empty()) c.group = groupFallback;
        if (c.name.empty()) c.name = c.url;
        c.id = stableHash(playlistId + "\n" + c.url);
        c.userAgent = userAgent;
        c.referrer = referrer;
        const bool radioAttr = haveInfo && util::lower(info.attr("radio")) == "true";
        c.type = classify(c, radioAttr);
        r.channels.push_back(std::move(c));

        haveInfo = false;
        info = ExtInf{};
        groupFallback.clear();
        userAgent.clear();
        referrer.clear();
    }

    if (r.channels.empty()) {
        r.error = "Nenhum canal encontrado na playlist";
        return r;
    }
    r.ok = true;
    return r;
}

ParseResult loadPlaylist(const std::string& source, const std::string& playlistId) {
    ParseResult r;
    const std::string src = util::trim(source);
    if (src.empty()) {
        r.error = "Origem vazia";
        return r;
    }

    std::string content;
    const std::string low = util::lower(src);
    if (util::startsWith(low, "http://") || util::startsWith(low, "https://")) {
        http::Response resp = http::get(src);
        if (!resp.ok()) {
            r.error = resp.status > 0
                ? "HTTP " + std::to_string(resp.status) + " ao baixar a playlist"
                : "Falha de rede: " + resp.error;
            LOG_W("loadPlaylist: " + r.error + " (" + src + ")");
            return r;
        }
        content = std::move(resp.body);
    } else {
        std::ifstream f(util::widen(src), std::ios::binary);
        if (!f) {
            r.error = "Não foi possível abrir o arquivo: " + src;
            LOG_W("loadPlaylist: " + r.error);
            return r;
        }
        content.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }

    if (util::trim(content).empty()) {
        r.error = "Playlist vazia";
        return r;
    }
    return parseM3u(content, playlistId);
}

} // namespace dfiptv::parser
