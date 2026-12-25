#pragma once
// Todos os erros de parser e checker que podem aparecer na tela, num lugar só.
// `key` é o que a interface traduz (não mude: os idiomas dependem dela);
// `pt` é o texto em português, usado no log e quando não há tradução.
// "{0}" é trocado pelo argumento (código HTTP ou caminho do arquivo).

#include <string>

namespace dfiptv::msg {

struct Message {
    const char* key;
    const char* pt;
};

inline constexpr Message kHtmlPage      {"playlist.error.html_page",      "Este endereço é uma página da web, não uma lista de canais."};
inline constexpr Message kTimeout       {"playlist.error.timeout",        "O servidor demorou demais para responder. Tente de novo."};
inline constexpr Message kNoHost        {"playlist.error.no_host",        "Sem internet, ou este endereço não existe."};
inline constexpr Message kCertificate   {"playlist.error.certificate",    "O certificado de segurança deste site foi recusado."};
inline constexpr Message kConnect       {"playlist.error.connect",        "Não foi possível conectar ao servidor da lista. Ele pode estar fora do ar ou bloqueado."};
inline constexpr Message kInvalidUrl    {"playlist.error.invalid_url",    "Este endereço não é válido."};
inline constexpr Message kDownload      {"playlist.error.download",       "Não foi possível baixar a lista. Confira a internet e o endereço."};
inline constexpr Message kInterrupted   {"playlist.error.interrupted",    "A conexão caiu no meio do download da lista. Tente de novo."};
inline constexpr Message kNotFound      {"playlist.error.not_found",      "A lista não foi encontrada neste endereço (erro {0})."};
inline constexpr Message kForbidden     {"playlist.error.forbidden",      "O servidor recusou o acesso a esta lista (erro {0})."};
inline constexpr Message kTooMany       {"playlist.error.too_many",       "O servidor pediu para esperar antes de baixar de novo (erro {0})."};
inline constexpr Message kServer        {"playlist.error.server",         "O servidor da lista está com problema (erro {0})."};
inline constexpr Message kHttp          {"playlist.error.http",           "O servidor não entregou a lista (erro {0})."};
inline constexpr Message kNoChannels    {"playlist.error.no_channels",    "Nenhum canal foi encontrado nesta lista."};
inline constexpr Message kEmptySource   {"playlist.error.empty_source",   "Informe um arquivo ou endereço."};
inline constexpr Message kOpenFile      {"playlist.error.open_file",      "Não foi possível abrir o arquivo: {0}"};
inline constexpr Message kEmptyList     {"playlist.error.empty_list",     "A lista está vazia."};
inline constexpr Message kCheckOffline  {"check.abort.no_internet",       "a internet parece estar fora do ar"};

// Troca "{0}" pelo argumento. Serve também para o texto já traduzido.
inline std::string format(std::string text, const std::string& arg) {
    if (const size_t p = text.find("{0}"); p != std::string::npos) text.replace(p, 3, arg);
    return text;
}

} // namespace dfiptv::msg
