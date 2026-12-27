#include "parser/M3uParser.h"
#include "core/Http.h"
#include "core/Log.h"
#include "core/Messages.h"
#include "core/Util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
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

// "esquema://" no INÍCIO da linha (no meio, seria texto ou HTML citando um link).
bool hasScheme(const std::string& line) {
    const size_t p = line.find("://");
    if (p == std::string::npos || p == 0 || p > 12) return false;
    return std::all_of(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(p), [](unsigned char c) {
        return c < 0x80 && (std::isalnum(c) || c == '+' || c == '-' || c == '.');
    });
}

bool hasExtension(const std::string& location, std::initializer_list<const char*> exts) {
    const std::string path = util::lower(location.substr(0, location.find_first_of("?#")));
    for (const char* e : exts)
        if (util::endsWith(path, e)) return true;
    return false;
}

// Aceita URL com esquema, caminho UNC/absoluto ou arquivo de mídia conhecido.
bool looksLikeLocation(const std::string& line) {
    if (line.find_first_of("<>\"") != std::string::npos) return false; // nunca aparecem crus em URL ou caminho
    if (hasScheme(line)) return true;
    if (util::startsWith(line, "\\\\")) return true;
    if (line.size() >= 2 && line[0] == '/' && line[1] != '/' && line[1] != '*') return true;
    if (line.size() >= 3 && line[1] == ':' && (line[2] == '\\' || line[2] == '/')) return true;
    return hasExtension(line, {".m3u", ".m3u8", ".ts", ".mp4", ".mkv", ".mpg", ".mpeg",
                               ".avi", ".mpd", ".mp3", ".aac"});
}

bool looksLikeHtml(const std::string& text) {
    const std::string head = util::lower(util::trim(text.substr(0, 4096)));
    if (head.empty() || head[0] != '<') return false;
    for (const char* tag : {"<!doctype html", "<html", "<head", "<body", "<meta", "<link", "<script", "<title"})
        if (head.find(tag) != std::string::npos) return true;
    return false;
}

// Bytes de áudio/vídeo em vez de texto.
bool looksBinary(const std::string& body) {
    if (body.size() > 188 && body[0] == 0x47 && body[188] == 0x47) return true; // MPEG-TS
    const std::string head = body.substr(0, 1024);
    return std::any_of(head.begin(), head.end(), [](unsigned char c) { return c < 0x09; });
}

void setError(ParseResult& r, const msg::Message& m, const std::string& arg = {}) {
    r.ok = false;
    r.errorKey = m.key;
    r.errorArg = arg;
    r.error = msg::format(m.pt, arg);
}

// Erro de download para o usuário; o detalhe técnico vai só para o log.
void setDownloadError(ParseResult& out, const http::Response& r) {
    const auto win = [&](const char* code) { return r.error.find(std::string("win32 ") + code) != std::string::npos; };
    if (r.error == "timeout" || win("12002")) return setError(out, msg::kTimeout);
    if (r.status == 0) {
        if (win("12007")) return setError(out, msg::kNoHost);
        if (win("12175") || win("12037") || win("12038") || win("12045") || win("12057") || win("12169"))
            return setError(out, msg::kCertificate);
        if (win("12029") || win("12030")) return setError(out, msg::kConnect);
        if (util::startsWith(r.error, "invalid url")) return setError(out, msg::kInvalidUrl);
        return setError(out, msg::kDownload);
    }
    const std::string code = std::to_string(r.status);
    if (r.status == 404 || r.status == 410) return setError(out, msg::kNotFound, code);
    if (r.status == 401 || r.status == 403 || r.status == 451) return setError(out, msg::kForbidden, code);
    if (r.status == 429) return setError(out, msg::kTooMany, code);
    if (r.status >= 500) return setError(out, msg::kServer, code);
    setError(out, msg::kHttp, code);
}

// --- codificação do texto --------------------------------------------------

constexpr unsigned kUtf8 = CP_UTF8;

bool isUtf8(const std::string& s) {
    return s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0) > 0;
}

bool hasHighByte(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c >= 0x80; });
}

std::string decode(const std::string& s, unsigned codePage) {
    if (s.empty() || codePage == kUtf8 || !hasHighByte(s)) return s;
    const int n = MultiByteToWideChar(codePage, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return s;
    std::wstring w(n, L'\0');
    MultiByteToWideChar(codePage, 0, s.data(), (int)s.size(), w.data(), n);
    return util::narrow(w);
}

// UTF-16 (com BOM, ou começando por '#') => UTF-8. Qualquer outra coisa volta igual.
std::string fromUtf16(const std::string& s) {
    if (s.size() < 4) return s;
    const auto b = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    size_t start = 0;
    bool big = false;
    if (b(0) == 0xFF && b(1) == 0xFE) start = 2;
    else if (b(0) == 0xFE && b(1) == 0xFF) { start = 2; big = true; }
    else if (b(0) == '#' && b(1) == 0 && b(3) == 0) {}
    else if (b(0) == 0 && b(1) == '#' && b(2) == 0) big = true;
    else return s;
    std::wstring w;
    w.reserve((s.size() - start) / 2);
    for (size_t i = start; i + 1 < s.size(); i += 2)
        w.push_back(static_cast<wchar_t>(big ? (b(i) << 8 | b(i + 1)) : (b(i + 1) << 8 | b(i))));
    return util::narrow(w);
}

unsigned codePageFromCharset(std::string name) {
    name = util::lower(util::trim(name));
    static const std::map<std::string, unsigned> known = {
        {"gb2312", 54936}, {"gbk", 54936}, {"gb18030", 54936}, {"x-gbk", 54936},
        {"big5", 950}, {"big5-hkscs", 950}, {"shift_jis", 932}, {"shift-jis", 932}, {"sjis", 932},
        {"x-sjis", 932}, {"windows-31j", 932}, {"euc-jp", 20932}, {"euc-kr", 949}, {"ks_c_5601-1987", 949},
        {"windows-1250", 1250}, {"windows-1251", 1251}, {"cp1251", 1251}, {"windows-1252", 1252},
        {"iso-8859-1", 1252}, {"latin1", 1252}, {"iso-8859-15", 28605}, {"iso-8859-2", 28592}, {"iso-8859-5", 28595},
        {"iso-8859-7", 28597}, {"windows-1253", 1253}, {"windows-1254", 1254}, {"iso-8859-9", 1254},
        {"windows-1255", 1255}, {"windows-1256", 1256}, {"windows-1257", 1257}, {"windows-1258", 1258},
        {"koi8-r", 20866}, {"koi8-u", 21866}, {"windows-874", 874}, {"tis-620", 874}};
    const auto it = known.find(name);
    return it == known.end() ? 0 : it->second;
}

// Nota de quanto as linhas parecem texto real em cada codificação (~0 a 1).
// Nas de 2 bytes, o que decide é cair na região dos caracteres mais usados.
double scoreDoubleByte(const std::vector<std::string>& lines, unsigned cp) {
    double sum = 0, bytes = 0;
    for (const auto& s : lines) {
        const auto at = [&](size_t i) { return i < s.size() ? static_cast<unsigned char>(s[i]) : 0; };
        for (size_t i = 0; i < s.size();) {
            const int c = at(i), t = at(i + 1);
            if (c < 0x80) { ++i; continue; }
            if (cp == 932 && c >= 0xA1 && c <= 0xDF) { sum += 0.1; bytes += 1; ++i; continue; } // katakana estreito
            double w = -1;
            size_t len = 2;
            if (cp == 54936) {
                if (c >= 0x81 && c <= 0xFE && t >= 0x30 && t <= 0x39 && at(i + 2) >= 0x81 && at(i + 3) >= 0x30 && at(i + 3) <= 0x39) { w = 0.3; len = 4; }
                else if (c >= 0x81 && c <= 0xFE && t >= 0x40 && t != 0x7F && t != 0xFF)
                    w = t < 0xA1 ? 0.1 : c >= 0xB0 && c <= 0xD7 ? 1.0 : c >= 0xD8 && c <= 0xF7 ? 0.3 : c >= 0xA1 && c <= 0xA9 ? 0.5 : 0.1;
            } else if (cp == 950) {
                if (c >= 0xA1 && c <= 0xF9 && ((t >= 0x40 && t <= 0x7E) || (t >= 0xA1 && t <= 0xFE)))
                    w = c >= 0xA4 && c <= 0xC6 ? 1.0 : c >= 0xC9 ? 0.3 : c <= 0xA3 ? 0.5 : 0.0;
            } else { // 932
                if (((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) && t >= 0x40 && t != 0x7F && t <= 0xFC)
                    w = c == 0x82 || c == 0x83 ? 1.1 : c >= 0x88 && c <= 0x97 ? 0.9 : c == 0x81 ? 0.5 : 0.2;
            }
            if (w < 0) len = 1;
            sum += w * static_cast<double>(len);
            bytes += static_cast<double>(len);
            i += len;
        }
    }
    return bytes > 0 ? sum / bytes : 0;
}

double scoreSingleByte(const std::vector<std::string>& lines, unsigned cp) {
    double sum = 0, bytes = 0;
    int evenRuns = 0, oddRuns = 0; // tamanho das sequências de bytes altos
    for (const auto& s : lines) {
        for (size_t i = 0; i < s.size();) {
            size_t e = i;
            while (e < s.size() && static_cast<unsigned char>(s[e]) >= 0x80) ++e;
            if (e > i) ++((e - i) % 2 ? oddRuns : evenRuns);
            i = e + 1;
        }
        const auto at = [&](size_t i) { return i < s.size() ? static_cast<unsigned char>(s[i]) : 0; };
        const auto ascii = [](int c) { return c < 0x80 && std::isalpha(c); };
        for (size_t i = 0; i < s.size(); ++i) {
            const int c = at(i), prev = i ? at(i - 1) : 0, next = at(i + 1);
            if (c < 0x80) continue;
            bytes += 1;
            if (cp == 1251) { // palavras inteiras de letras altas, sem maiúscula no meio
                const bool letter = c >= 0xC0 || c == 0xA8 || c == 0xB8 || c == 0xB2 || c == 0xB3 || c == 0xAF || c == 0xBF || c == 0xAA || c == 0xBA;
                if (!letter) sum += c == 0xAB || c == 0xBB || c == 0xB9 || c == 0x96 || c == 0x97 ? 0.3 : -0.3;
                else if (ascii(prev) || ascii(next)) sum += 0.0;
                else if (c >= 0xC0 && c <= 0xDF && prev >= 0xE0) sum += -0.5;
                else sum += std::string("\xE0\xEE\xE5\xE8\xED\xF2\xF1\xF0\xEB\xE2").find(static_cast<char>(c | 0x20)) != std::string::npos ? 1.0 : 0.75;
            } else {          // latino: letra acentuada isolada entre letras comuns
                const bool letter = c >= 0xC0 && c != 0xD7 && c != 0xF7;
                const int run = 1 + (prev >= 0x80) + (next >= 0x80);
                if (!letter) sum += (c >= 0x91 && c <= 0x97) || c == 0xAA || c == 0xBA || c == 0xAE || c == 0x99 ? 0.3 : -0.3;
                else if (run == 3 || !(ascii(prev) || ascii(next))) sum += run == 1 ? 0.5 : -0.2;
                else sum += run == 1 ? 1.0 : 0.6;
            }
        }
    }
    if (bytes == 0) return 0;
    // Só sequências pares: quase certo que são pares de bytes (chinês), não letras
    // soltas. Cada sequência a mais dobra a certeza.
    double score = sum / bytes;
    if (cp == 1251 && oddRuns == 0 && evenRuns > 1) score -= 0.5 * (1.0 - std::pow(0.5, evenRuns - 1));
    return score;
}

struct TextCodec {
    unsigned codePage = kUtf8;
    bool     onlyInvalid = true; // lista quase toda UTF-8: converte só os trechos inválidos
    std::string operator()(const std::string& raw) const {
        if (codePage == kUtf8 || (onlyInvalid && isUtf8(raw))) return raw;
        return decode(raw, codePage);
    }
};

// UTF-8 válido nunca é convertido. Senão, escolhe pelo conteúdo; o charset do
// servidor desempata (muitos mandam um valor padrão que não é o do arquivo).
TextCodec detectCodec(const std::string& text, const std::string& charsetHint) {
    TextCodec codec;
    if (isUtf8(text)) return codec;

    std::vector<std::string> bad;
    size_t badBytes = 0, goodLines = 0, pos = 0;
    while (pos < text.size()) {
        const size_t eol = std::min(text.find('\n', pos), text.size());
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (!hasHighByte(line)) continue;
        if (isUtf8(line)) { ++goodLines; continue; }
        if (badBytes < 512 * 1024) { badBytes += line.size(); bad.push_back(std::move(line)); }
    }
    codec.onlyInvalid = goodLines > bad.size();

    const unsigned hint = codePageFromCharset(charsetHint);
    double best = -10;
    const auto consider = [&](unsigned cp, double score) {
        if (cp == hint) score += cp == 1252 ? 0.1 : 0.25;
        if (score > best) { best = score; codec.codePage = cp; }
    };
    consider(1252, scoreSingleByte(bad, 1252));
    consider(1251, scoreSingleByte(bad, 1251));
    for (unsigned cp : {54936u, 950u, 932u}) consider(cp, scoreDoubleByte(bad, cp));
    // Codificação que não sabemos medir: vale o que o servidor declarou.
    const bool measured = hint == 1252 || hint == 1251 || hint == 54936 || hint == 950 || hint == 932;
    if (hint && !measured) codec.codePage = hint;
    else if (codec.codePage == 1252) {
        // Turco (1254) só difere do 1252 nestas seis letras, raras nas outras línguas.
        for (const auto& l : bad)
            if (l.find_first_of("\xD0\xDD\xDE\xF0\xFD\xFE") != std::string::npos) codec.codePage = 1254;
    }
    return codec;
}

// URL com bytes fora do UTF-8: o servidor espera os bytes originais, em %XX.
std::string percentEncodeHigh(const std::string& s) {
    std::string out;
    char buf[4];
    for (unsigned char c : s) {
        if (c < 0x80) { out += static_cast<char>(c); continue; }
        std::snprintf(buf, sizeof buf, "%%%02X", c);
        out += buf;
    }
    return out;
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

ParseResult parseM3u(const std::string& content, const std::string& playlistId, const std::string& charsetHint) {
    ParseResult r;
    std::string text = fromUtf16(content);
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        text.erase(0, 3); // BOM UTF-8

    if (looksLikeHtml(text)) {
        setError(r, msg::kHtmlPage);
        return r;
    }
    // O texto é lido nos bytes originais e só os campos são convertidos: nenhum
    // separador do M3U aparece dentro de um caractere destas codificações.
    const TextCodec toUtf8 = detectCodec(text, charsetHint);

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
        // O id vem sempre dos bytes originais: converter texto não muda favoritos nem escondidos.
        c.id = stableHash(playlistId + "\n" + line);
        const std::string shownUrl = toUtf8(line);
        c.url = isUtf8(line) && shownUrl == line ? line : hasScheme(line) ? percentEncodeHigh(line) : shownUrl;
        c.playlistId = playlistId;
        if (haveInfo) {
            c.name = toUtf8(info.name);
            c.logo = toUtf8(info.attr("tvg-logo"));
            c.tvgId = toUtf8(info.attr("tvg-id"));
            c.group = toUtf8(info.attr("group-title"));
            if (c.name.empty()) c.name = toUtf8(info.attr("tvg-name"));
        }
        if (c.group.empty()) c.group = toUtf8(groupFallback);
        if (c.name.empty()) c.name = shownUrl;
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
        setError(r, msg::kNoChannels);
        return r;
    }
    r.ok = true;
    return r;
}

std::string normalizeSource(const std::string& source) {
    const std::string src = util::trim(source);
    const std::string low = util::lower(src);
    std::string rest;
    for (const char* prefix : {"https://github.com/", "http://github.com/", "https://www.github.com/", "http://www.github.com/"})
        if (util::startsWith(low, prefix)) rest = src.substr(std::string(prefix).size());
    if (rest.empty()) return src;

    rest = rest.substr(0, rest.find_first_of("?#"));
    // <usuário>/<repositório>/(blob|raw)/<ramo>/<arquivo...>
    const std::vector<std::string> parts = util::split(rest, '/');
    if (parts.size() < 5 || (parts[2] != "blob" && parts[2] != "raw") || parts[4].empty()) return src;
    std::string out = "https://raw.githubusercontent.com/" + parts[0] + "/" + parts[1];
    for (size_t i = 3; i < parts.size(); ++i) out += "/" + parts[i];
    return out;
}

ParseResult loadPlaylist(const std::string& source, const std::string& playlistId) {
    ParseResult r;
    const std::string src = normalizeSource(source);
    if (src.empty()) {
        setError(r, msg::kEmptySource);
        return r;
    }

    // A origem já é o stream (não uma lista): vira um canal único.
    const auto single = [&] { return parseM3u(src, playlistId); };

    std::string content;
    std::string charset; // informado pelo servidor
    const std::string low = util::lower(src);
    const bool isHttp = util::startsWith(low, "http://") || util::startsWith(low, "https://");
    if (isHttp) {
        if (hasExtension(src, {".ts", ".mp4", ".mkv", ".mpg", ".mpeg", ".avi", ".mpd", ".mp3", ".aac"})) return single();
        http::Request req;
        req.url = src;
        req.maxBytes = 128 * 1024 * 1024; // um stream sem extensão nunca terminaria
        req.totalTimeoutMs = 90000;
        http::Response resp = http::send(req);
        resp.body = fromUtf16(resp.body); // UTF-16 tem bytes zero e pareceria mídia
        if (resp.ok() && looksBinary(resp.body)) return single();
        const auto len = resp.headers.find("content-length");
        const bool cut = resp.error == "timeout" ||
                         // Folga: numa resposta minúscula com gzip, o tamanho anunciado passa do real.
                         (len != resp.headers.end() &&
                          resp.body.size() + 64 < std::strtoull(len->second.c_str(), nullptr, 10));
        if (!resp.ok() || cut) {
            if (resp.ok() && resp.error != "timeout") setError(r, msg::kInterrupted);
            else setDownloadError(r, resp);
            LOG_W("loadPlaylist: HTTP " + std::to_string(resp.status) + " " + resp.error + " (" + src + ")");
            return r;
        }
        const std::string type = util::lower(resp.headers["content-type"]);
        if (const size_t p = type.find("charset="); p != std::string::npos) {
            charset = type.substr(p + 8);
            charset = util::trim(util::replaceAll(charset.substr(0, charset.find(';')), "\"", ""));
        }
        content = std::move(resp.body);
    } else if (hasScheme(src) && !util::startsWith(low, "file://")) {
        return single(); // rtsp://, udp://, rtmp://...
    } else {
        std::ifstream f(util::widen(src), std::ios::binary);
        if (!f) {
            setError(r, msg::kOpenFile, src);
            LOG_W("loadPlaylist: " + r.error);
            return r;
        }
        content.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }

    if (util::trim(content).empty()) {
        setError(r, msg::kEmptyList);
        return r;
    }
    // Manifesto HLS (variantes ou segmentos), e não uma lista de canais.
    if (isHttp && (content.find("#EXT-X-STREAM-INF") != std::string::npos ||
                   content.find("#EXT-X-TARGETDURATION") != std::string::npos))
        return single();
    r = parseM3u(content, playlistId, charset);
    if (!r.ok) LOG_W("loadPlaylist: " + r.error + " (" + src + ")");
    return r;
}

} // namespace dfiptv::parser
