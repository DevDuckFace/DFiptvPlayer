#pragma once
// A tradução, com qualquer modelo que o llama-server abra. O pedido usa o formato de conversa
// que vem dentro do próprio arquivo.

#include "Server.h"

namespace dfiptv::subtitles {

class Translator {
public:
    Translator(const std::wstring& serverDir, const std::wstring& model) : m_server(serverDir, model) {
        const auto props = m_server.ask("/props", nullptr, never);
        const std::string format = props.is_object() ? props.value("chat_template", "") : "";
        // Os modelos que só traduzem (PLaMo) recebem o idioma à parte e o texto sem mais nada.
        m_bare = format.find("target_lang") != std::string::npos;
    }

    // `begun`: começo da tradução que já está na tela; a resposta continua dele, e o inclui.
    // "" = cancelada ou resposta sem sentido.
    std::string translate(const std::string& text, const std::string& target, const std::string& begun, const Server::Cancelled& cancelled) {
        const auto& [before, after] = around(target);
        if (before.empty() && after.empty()) return {};
        // As marcas de conversa são tokens especiais; o texto falado nunca pode virar uma.
        std::string plain;
        for (const char c : text) { plain += c; if (c == '<') plain += ' '; }
        std::vector<std::string> stop = {"<|plamo:", "\n"};
        const int limit = 24 + int(text.size());   // um token tem uns 3 bytes ou mais: dá três vezes a fala
        for (;;) {
            bool finished = false;
            const std::string out = clean(begun + m_server.complete(before + plain + after + begun, limit, stop, cancelled, finished));
            if (!finished) return {};   // cancelada, ou está se repetindo
            if (!out.empty() || stop.size() == 1) return out;
            stop.pop_back();   // há modelos que pulam uma linha antes de responder
        }
    }

private:
    static bool never() { return false; }

    // O que o formato do modelo põe antes e depois do texto, para cada idioma.
    const std::pair<std::string, std::string>& around(const std::string& target) {
        static const std::map<std::string, const char*> kNames = {
            {"pt", "Portuguese"}, {"en", "English"}, {"es", "Spanish"}, {"fr", "French"}, {"de", "German"},
            {"it", "Italian"}, {"tr", "Turkish"}, {"ru", "Russian"}, {"zh", "Chinese"}};
        auto& found = m_around[target];
        const auto name = kNames.find(target);
        if (!found.first.empty() || name == kNames.end()) return found;
        const std::string mark = "TEXT0TO0TRANSLATE";
        const std::string content = m_bare ? mark : std::string("Translate the following text into ") + name->second
            + ". Note that you should only output the translated result without any additional explanation:\n\n" + mark;
        const auto r = m_server.ask("/apply-template", {{"messages", {{{"role", "user"}, {"content", content}}}},
            {"chat_template_kwargs", {{"target_lang", target == "zh" ? "zh-hans" : target}, {"enable_thinking", false}}}}, never);
        const std::string all = r.is_object() ? r.value("prompt", "") : "";
        if (const size_t at = all.find(mark); at != std::string::npos) found = {all.substr(0, at), all.substr(at + mark.size())};
        return found;
    }

    static std::string clean(std::string s) {
        const size_t a = s.find_first_not_of(" \n\r\t");
        if (a == std::string::npos) return {};
        s = s.substr(a, s.find('\n', a) - a);
        s.erase(s.find_last_not_of(" \r\t") + 1);
        return s;
    }

    Server m_server;
    bool   m_bare = false;
    std::map<std::string, std::pair<std::string, std::string>> m_around;
};

} // namespace dfiptv::subtitles
