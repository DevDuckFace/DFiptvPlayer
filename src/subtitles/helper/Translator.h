#pragma once
// A tradução, com qualquer modelo que o llama-server abra. O pedido usa o formato de conversa
// que vem dentro do próprio arquivo ou, sem ele, o que o llama-server usa por conta própria.

#include "Dialogue.h"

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
        Dialogue* const talk = around(target);
        if (!talk) return {};
        // As marcas de conversa são tokens especiais; o texto falado nunca pode virar uma.
        std::string plain;
        for (const char c : text) { plain += c; if (c == '<') plain += ' '; }
        std::vector<std::string> stop = {"<|plamo:", "\n"};
        const int limit = 24 + int(text.size());   // um token tem uns 3 bytes ou mais: dá três vezes a fala
        for (;;) {
            bool finished = false;
            const std::string raw = m_server.complete(talk->before + plain + talk->after + begun, limit + (talk->stubborn() ? 512 : 0), stop, cancelled, finished);
            if (cancelled()) return {};
            if (talk->silence(raw)) continue;
            const std::string out = clean(begun + withoutThinking(raw));
            if (!finished) return {};   // está se repetindo
            if (!out.empty() || stop.size() == 1) return out;
            stop.pop_back();   // há modelos que pulam uma linha antes de responder
        }
    }

private:
    static bool never() { return false; }

    // O que vai antes e depois do texto, para cada idioma; nulo = não é um dos nossos.
    Dialogue* around(const std::string& target) {
        static const std::map<std::string, const char*> kNames = {
            {"pt", "Portuguese"}, {"en", "English"}, {"es", "Spanish"}, {"fr", "French"}, {"de", "German"},
            {"it", "Italian"}, {"tr", "Turkish"}, {"ru", "Russian"}, {"zh", "Chinese"}};
        const auto name = kNames.find(target);
        if (name == kNames.end()) return nullptr;
        if (const auto known = m_around.find(target); known != m_around.end()) return &known->second;
        const std::string mark = "TEXT0TO0TRANSLATE";
        const std::string content = m_bare ? mark : std::string("Translate the following text into ") + name->second
            + ". Note that you should only output the translated result without any additional explanation:\n\n" + mark;
        return &(m_around[target] = Dialogue::ask(m_server, content, mark, {{"target_lang", target == "zh" ? "zh-hans" : target}}));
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
    std::map<std::string, Dialogue> m_around;
};

} // namespace dfiptv::subtitles
