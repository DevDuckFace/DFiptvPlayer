// Traduções: todos os idiomas têm as mesmas chaves e os mesmos marcadores, toda
// chave usada no código existe, e não sobrou texto fixo nas telas.
// Uso: test_i18n.exe <pasta src>
#include "core/I18n.h"
#include "subtitles/TinyPacks.h"
#include "core/Messages.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace dfiptv;

static int g_fail = 0, g_checks = 0;
static void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) { ++g_fail; std::printf("FALHOU: %s\n", what.c_str()); }
}

static std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static std::set<std::string> markers(const std::string& s) {
    static const std::regex re(R"(\{\d\}|%[a-z])");
    return {std::sregex_token_iterator(s.begin(), s.end(), re), {}};
}

int main(int argc, char** argv) {
    const fs::path src = argc > 1 ? fs::u8path(argv[1]) : fs::path("../src");
    const std::vector<std::string> langs{"pt", "en", "es", "fr", "de", "it", "tr", "ru", "zh"};

    // 1. Arquivos: mesmas chaves e marcadores que o inglês.
    std::map<std::string, std::map<std::string, std::string>> text;
    const std::regex row(R"re(T\("([^"]+)", "([^"\\]*(?:\\.[^"\\]*)*)"\))re");
    for (const auto& l : langs) {
        std::istringstream in(read(src / "core" / "lang" / (l + ".inc")));
        int lines = 0;
        for (std::string line; std::getline(in, line);) {
            if (line.empty() || line.rfind("//", 0) == 0) continue;
            std::smatch m;
            ++lines;
            check(std::regex_match(line, m, row), l + ": linha inválida: " + line);
            if (!m.empty()) check(text[l].emplace(m[1], m[2]).second, l + ": chave repetida: " + m[1].str());
        }
        check(lines > 100, l + ": arquivo vazio ou ausente");
    }
    const std::regex suffix(R"(\.(one|few|other)$)");
    std::map<std::string, std::set<std::string>> forms;   // chave de plural -> não usada direto
    auto required = [&](const std::string& l) -> std::set<std::string> {
        if (l == "zh") return {"other"};
        if (l == "ru") return {"one", "few", "other"};
        return {"one", "other"};
    };
    std::set<std::string> base;                           // chaves como o código as usa
    for (const auto& [key, t] : text["en"]) {
        std::smatch m;
        base.insert(std::regex_search(key, m, suffix) ? m.prefix().str() : key);
    }
    for (const auto& l : langs) {
        for (const auto& key : base) {
            std::set<std::string> want{key};
            if (!text["en"].count(key)) { want.clear(); for (const auto& f : required(l)) want.insert(key + "." + f); }
            const std::string model = text["en"].count(key) ? text["en"][key] : text["en"][key + ".other"];
            for (const auto& k : want) {
                check(text[l].count(k) > 0, l + ": falta " + k);
                if (text[l].count(k)) check(markers(text[l][k]) == markers(model), l + ": marcadores diferentes em " + k);
                if (text[l].count(k)) check(!text[l][k].empty(), l + ": vazio " + k);
            }
        }
        for (const auto& [key, t] : text[l]) {
            std::smatch m;
            check(base.count(std::regex_search(key, m, suffix) ? m.prefix().str() : key) > 0, l + ": chave sem par no inglês: " + key);
        }
    }

    // 2. Código: chaves que existem, e nenhum texto fixo nas telas.
    const std::regex key(R"re("((?:nav|common|selection|type|count|ago|channel|browser|favorites|playlists|add|rename|remove|check|player|config|app|playlist\.error|check\.abort|subs|models|look|capture|tiny|subtitles\.(?:error|model|update|tiny))\.[a-z0-9_.]+)")re");
    std::set<std::string> used;
    for (const char* dir : {"ui", "app", "player", "core", "subtitles", "subtitles/helper", "."}) {
        for (const auto& e : fs::directory_iterator(src / dir)) {
            const std::string ext = e.path().extension().string();
            if (ext != ".cpp" && ext != ".h") continue;
            std::istringstream in(read(e.path()));
            const std::string file = e.path().filename().string();
            const bool screen = std::string(dir) == "ui" || std::string(dir) == "app";
            int n = 0;
            for (std::string line; std::getline(in, line);) {
                ++n;
                const std::string at = file + ":" + std::to_string(n);
                if (file != "I18n.h") {
                    for (std::sregex_iterator it(line.begin(), line.end(), key), end; it != end; ++it) {
                        used.insert((*it)[1]);
                        check(base.count((*it)[1]) > 0, at + ": chave inexistente " + (*it)[1].str());
                    }
                }
                if (!screen) continue;
                const auto comment = line.find("//");
                const auto quote = line.find('"');
                if (quote == std::string::npos || (comment != std::string::npos && comment < quote)) continue;
                // Não vão para a tela: log, medidas, argumentos de teste e nomes de sistema.
                if (std::regex_search(line, std::regex(R"(LOG_|logCut|perfMark|placement buffer|#include|#pragma|kClassName|parsed|#error)"))) continue;
                static const std::regex literal(R"re("((?:[^"\\]|\\.)*)")re");
                for (std::sregex_iterator it(line.begin(), line.end(), literal), end; it != end; ++it) {
                    const std::string s = (*it)[1];
                    static const std::set<std::string> allowed{"DF IPTV Player", "DF IPTV Player ", "DF IPTV", "Segoe UI", "Comic Sans MS", "Trebuchet MS", "Arial", "Verdana", "Georgia", "Consolas",
                                                              "#version 330"};
                    if (allowed.count(s)) continue;
                    static const std::regex accent("[\xC3-\xD1][\x80-\xBF]"), words(R"([A-Za-z]{2,} [A-Za-z]{2,}|^[A-Z][a-z]{3,}(\.\.\.)?$)");
                    const bool font = file == "Fonts.cpp";
                    check(font || (!std::regex_search(s, accent) && !std::regex_search(s, words)), at + ": texto fixo \"" + s + "\"");
                }
            }
        }
    }
    const std::string messages = read(src / "core" / "Messages.h");
    for (std::sregex_iterator it(messages.begin(), messages.end(), key), end; it != end; ++it) {
        used.insert((*it)[1]);
        check(base.count((*it)[1]) > 0, "Messages.h: sem tradução " + (*it)[1].str());
    }
    for (const auto& k : base) check(used.count(k) > 0, "chave sem uso: " + k);

    // 3. Funções.
    using i18n::Lang;
    const std::string saved = i18n::msg("count.channels", 11543);
    i18n::setLanguage(Lang::Pt); check(i18n::text(saved) == "11.543 canais", "pt: milhar");
    check(i18n::trf("count.channels", 1) == "1 canal", "pt: singular");
    i18n::setLanguage(Lang::En); check(i18n::text(saved) == "11,543 channels", "en: a mensagem guardada muda de idioma");
    i18n::setLanguage(Lang::Ru);
    check(i18n::trf("count.channels", 21) == "21 канал", "ru: 21");
    check(i18n::trf("count.channels", 3) == "3 канала", "ru: 3");
    check(i18n::trf("count.channels", 12) == "12 каналов", "ru: 12");
    i18n::setLanguage(Lang::Zh); check(i18n::trf("count.channels", 1) == "1 个频道", "zh");
    check(i18n::text("Canal comum") == "Canal comum", "texto comum volta igual");
    check(i18n::trf("playlist.error.open_file", std::string("C:\\{0}\\a.m3u")).find("C:\\{0}\\a.m3u") != std::string::npos, "argumento com marcador fica como veio");
    // Os idiomas falados do TinyASR: nome em todos os idiomas do app, sem letra perdida.
    std::vector<std::string> spoken;
    for (const auto& pack : subtitles::tinyPacks()) spoken.insert(spoken.end(), pack.languages.begin(), pack.languages.end());
    for (int i = 0; i < static_cast<int>(Lang::Count); ++i) {
        i18n::setLanguage(static_cast<Lang>(i));
        std::set<std::string> seen;
        for (const auto& c : spoken) {
            const std::string name = i18n::languageName(c);
            check(!name.empty() && name != c && name.find('?') == std::string::npos, langs[static_cast<std::size_t>(i)] + ": sem nome para " + c);
            check(seen.insert(name).second, langs[static_cast<std::size_t>(i)] + ": nome repetido " + name);
            check(i18n::languageMatches(c, name), "busca pelo próprio nome: " + c);
        }
    }
    for (const auto& c : spoken) check(!i18n::nativeLanguageName(c).empty(), "sem nome nativo: " + c);
    i18n::setLanguage(Lang::Pt);
    check(i18n::languageTitle("fr") == "Francês" && i18n::languageMatches("fr", "frances") && i18n::languageMatches("de", "DEUT") && !i18n::languageMatches("fr", "alem"), "pt: nome e busca");
    i18n::setLanguage(Lang::Tr); check(i18n::capitalized("ingilizce") == "İngilizce", "tr: I com ponto");
    Lang l{};
    check(i18n::fromCode("de", l) && l == Lang::De && !i18n::fromCode("xx", l), "fromCode");

    std::printf("test_i18n: %d verificações, %d falhas, %zu textos x %zu idiomas\n", g_checks, g_fail, base.size(), langs.size());
    return g_fail ? 1 : 0;
}
