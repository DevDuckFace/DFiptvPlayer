#pragma once
// O que um modelo de conversa escreve além da resposta: pensamento, aspas, linhas a mais. Só texto.

#include "Phrases.h"

#include <string>
#include <string_view>
#include <utility>

namespace dfiptv::subtitles {

// Como os modelos marcam o começo e o fim do pensamento.
inline constexpr std::pair<std::string_view, std::string_view> kThinking[] = {
    {"<think>", "</think>"}, {"<thinking>", "</thinking>"}, {"<thought>", "</thought>"}, {"[THINK]", "[/THINK]"}, {"<seed:think>", "</seed:think>"},
    {"<|channel>thought", "<channel|>"}, {"<|START_THINKING|>", "<|END_THINKING|>"}, {"<|channel|>analysis<|message|>", "<|end|>"}};

inline std::string trimmed(std::string_view s) {
    const size_t a = s.find_first_not_of(" \n\r\t");
    return a == s.npos ? std::string() : std::string(s.substr(a, s.find_last_not_of(" \n\r\t") + 1 - a));
}

// O pedido termina com o pensamento aberto? Devolve o que o fecha, para o modelo já responder.
inline std::string closesThinking(std::string_view prompt) {
    for (const auto& [open, close] : kThinking)
        if (const size_t at = prompt.rfind(open); at != prompt.npos && trimmed(prompt.substr(at + open.size())).empty()) return "\n" + std::string(close) + "\n\n";
    return {};
}
// A resposta começa a pensar? Devolve um pensamento vazio, para pôr no fim do pedido e perguntar de novo.
inline std::string emptyThinking(std::string_view answer) {
    const std::string s = trimmed(answer);
    for (const auto& [open, close] : kThinking) if (s.rfind(open, 0) == 0) return std::string(open) + "\n\n" + std::string(close) + "\n\n";
    return {};
}
// Sem o pensamento, feito ou pela metade.
inline std::string withoutThinking(std::string s) {
    for (const auto& [open, close] : kThinking) {
        for (size_t at; (at = s.find(open)) != s.npos;) {
            const size_t end = s.find(close, at + open.size());
            s.erase(at, end == s.npos ? s.npos : end + close.size() - at);
        }
        if (const size_t end = s.find(close); end != s.npos) s.erase(0, end + close.size());   // foi aberto no pedido
    }
    return s;
}

// A transcrição numa linha só e sem as aspas em volta. `whole`: a frase acabou; antes disso, a aspa
// do fim ainda pode ser de uma palavra citada.
inline std::string plainSpeech(std::string answer, bool whole) {
    answer = withoutThinking(std::move(answer));
    std::string s;
    for (const char c : answer) {
        const char k = c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
        if (k != ' ' || (!s.empty() && s.back() != ' ')) s += k;
    }
    if (whole && !s.empty() && s.back() == ' ') s.pop_back();
    static constexpr std::pair<std::string_view, std::string_view> kQuotes[] = {{"\"", "\""}, {"\xE2\x80\x9C", "\xE2\x80\x9D"}, {"\xC2\xAB", "\xC2\xBB"}, {"\xE3\x80\x8C", "\xE3\x80\x8D"}, {"`", "`"}};
    for (const auto& [open, close] : kQuotes) {
        if (s.rfind(open, 0) == 0 && s.find(close, open.size()) >= s.size() - close.size()) s.erase(0, open.size());   // a que fecha é a do fim, ou ainda não veio
        else if (!whole || s.size() < close.size() || s.find(close) != s.size() - close.size() || (open != close && s.find(open) != s.npos)) continue;   // a de abertura saiu numa resposta anterior
        if (whole && s.size() >= close.size() && s.compare(s.size() - close.size(), close.size(), close) == 0) s.erase(s.size() - close.size());
        break;
    }
    return whole ? trimmed(s) : s;
}

// O começo igual das duas, até o fim da última palavra inteira nas duas.
inline std::string agreed(std::string_view a, std::string_view b) {
    size_t end = 0;
    for (size_t i = 0, before = 0; i < a.size() && i < b.size(); before = i) {
        size_t j = i;
        const char32_t c = nextChar(a, i), d = nextChar(b, j);
        if (c != d || i != j) break;
        if (c == ' ') end = before;
        else if (isWide(c)) end = i;
        if (i == a.size() && (i == b.size() || b[i] == ' ')) end = i;
    }
    return std::string(b.substr(0, end));
}

// Junta a continuação ao começo que o modelo recebeu pronto: há os que não repetem o espaço entre os dois.
inline std::string joined(const std::string& begun, const std::string& rest) {
    if (begun.empty() || rest.empty()) return begun + rest;
    size_t i = 0;
    const char32_t next = nextChar(rest, i), last = lastChar(begun);
    const bool letter = (next >= '0' && next <= '9') || (next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z') || (next >= 0xC0 && !isWide(next) && !(next >= 0x2000 && next < 0x2070));
    return letter && last != ' ' && !isWide(last) ? begun + ' ' + rest : begun + rest;
}

} // namespace dfiptv::subtitles
