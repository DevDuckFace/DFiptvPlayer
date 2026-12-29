#pragma once
// O pedido no formato de conversa do próprio modelo: o que vem antes e depois do conteúdo.

#include "../Answer.h"
#include "Server.h"

namespace dfiptv::subtitles {

struct Dialogue {
    std::string before, after;
    bool        silenced = false;   // já lhe demos um pensamento vazio

    // `content` tem `mark` onde entrará o texto ou o som. Sem formato no arquivo, o llama-server
    // aplica o dele; se nem isso der, vai o conteúdo puro.
    static Dialogue ask(Server& server, const std::string& content, const std::string& mark, nlohmann::json options = nlohmann::json::object()) {
        options["enable_thinking"] = false;
        std::string all;
        try {
            const auto r = server.ask("/apply-template", {{"messages", {{{"role", "user"}, {"content", content}}}}, {"chat_template_kwargs", options}}, [] { return false; });
            if (r.is_object()) all = r.value("prompt", "");
        } catch (const Failure&) {}   // se foi o servidor que parou, o pedido seguinte acusa
        if (all.find(mark) == std::string::npos) all = content + "\n\n";
        const size_t at = all.find(mark);
        Dialogue d{all.substr(0, at), all.substr(at + mark.size()), false};
        d.after += closesThinking(d.after);
        return d;
    }
    // A resposta começou a pensar mesmo assim? Fecha o pensamento já no pedido; true = pergunte de novo. Só uma vez.
    bool silence(const std::string& answer) {
        const std::string empty = silenced ? "" : emptyThinking(answer);
        if (empty.empty()) return false;
        silenced = true;
        after += empty;
        return true;
    }
    // Pensa apesar de tudo: a resposta precisa de lugar para isso, e o pensamento é jogado fora.
    bool stubborn() const { return silenced; }
};

} // namespace dfiptv::subtitles
