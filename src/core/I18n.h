#pragma once
// Textos do programa em nove idiomas. Um arquivo por idioma em src/core/lang/*.inc,
// uma chave por texto; o que faltar num idioma aparece em inglês.
//
//   tr("common.open")                    -> "Abrir" / "Open" / ...
//   trf("count.channels", n)             -> "1 canal", "11.543 canais" (plural e milhar do idioma)
//   std::string m = msg("check.done", 3, 1);   guarda a chave e os argumentos...
//   text(m)                              -> ...e vira texto no idioma do momento
//
// Regras: guarde com msg() e mostre com text() tudo o que fica na memória, para mudar
// junto com o idioma. Nome de canal, playlist e categoria nunca passa por aqui.
// Marcadores: {0}, {1}... Plural: chaves "x.one", "x.few" (só russo) e "x.other",
// escolhidas pelo primeiro argumento numérico.
// Tudo é seguro entre threads: as tabelas são constantes e o idioma é atômico.

#include <cstdint>
#include <initializer_list>
#include <string>
#include <type_traits>
#include <vector>

namespace dfiptv::i18n {

enum class Lang { Pt, En, Es, Fr, De, It, Tr, Ru, Zh, Count };

void        setLanguage(Lang lang);
Lang        language();
const char* code(Lang lang);                 // "pt", "en"... (config.json)
const char* nativeName(Lang lang);           // "Português", "中文"...
bool        fromCode(const std::string& code, Lang& out);
Lang        systemLanguage();                // idioma do Windows, ou inglês

// Texto fixo. O ponteiro vale para sempre. Chave desconhecida volta como veio.
const char* tr(const char* key);

struct Arg {
    std::string text;
    bool        number = false;
    Arg(const char* s) : text(s) {}
    Arg(std::string s) : text(std::move(s)) {}
    template <class N, class = std::enable_if_t<std::is_integral_v<N>>>
    Arg(N n) : text(std::to_string(n)), number(true) {}
};

std::string encode(const char* key, std::initializer_list<Arg> args);
// Mensagem guardada -> texto no idioma atual. Texto comum volta igual.
std::string text(const std::string& message);
std::string number(uint64_t n);              // 11.543 / 11,543 / 11 543

template <class... A> std::string msg(const char* key, const A&... args) { return encode(key, {Arg(args)...}); }
template <class... A> std::string trf(const char* key, const A&... args) { return text(msg(key, args...)); }

// Qualquer idioma ("ka", "yue"), pelo nome no idioma do app: vem da ICU do Windows; sem ela, o nome
// nativo, também do Windows. Pode ter letras fora de allText(): desenhe com as funções de Theme.h.
std::string languageName(const std::string& code);    // para o meio da frase: "georgiano"
std::string languageTitle(const std::string& code);   // para listas: "Georgiano"
std::string nativeLanguageName(const std::string& code);
std::string capitalized(const std::string& s);        // a primeira letra, pelas regras do idioma do app
// Busca pelo nome no idioma do app, pelo nativo ou pelo código, sem ligar para acento e maiúscula.
bool        languageMatches(const std::string& code, const std::string& search);
void        sortByName(std::vector<std::string>& codes);

// Todos os textos de um idioma, em sequência: define que letras a fonte precisa ter.
const std::string& allText(Lang lang);

} // namespace dfiptv::i18n
