// Substituto de src/core/I18n.cpp para o harness: mostra a chave e os argumentos,
// sem depender das tabelas de idioma.
#include "core/I18n.h"

namespace dfiptv::i18n {
std::string encode(const char* key, std::initializer_list<Arg> args) {
    std::string out = key;
    for (const Arg& a : args) out += " [" + a.text + "]";
    return out;
}
std::string text(const std::string& message) { return message; }
const char* tr(const char* key) { return key; }
} // namespace dfiptv::i18n
