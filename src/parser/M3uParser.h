#pragma once
// CAMADA: PARSER. Responsável por: ler M3U/M3U8 (texto ou arquivo/URL) e
// devolver models::Channel. Não toca na UI, no VLC nem no storage.
// Implementação: sessão "parser/storage".

#include "models/Channel.h"
#include "models/Playlist.h"

#include <string>
#include <vector>

namespace dfiptv::parser {

struct ParseResult {
    bool ok = false;
    std::string error;                       // preenchido quando ok == false
    std::vector<models::Channel> channels;
};

// Parseia o conteúdo já carregado de uma M3U/M3U8.
//  - Entradas: #EXTM3U, #EXTINF:<dur> attr="..." ...,<nome>, seguido da URL.
//  - Atributos lidos: tvg-id, tvg-name, tvg-logo, group-title.
//  - Linhas #EXTVLCOPT / #EXTGRP são toleradas (EXTGRP vira grupo se faltar group-title).
//  - Linha de URL sem #EXTINF gera canal com nome = URL.
//  - Aceita BOM UTF-8 e finais de linha CRLF.
//  - Gera Channel::id estável (hash de playlistId + url).
ParseResult parseM3u(const std::string& content, const std::string& playlistId);

// Carrega uma playlist de um caminho local ou URL http(s) e chama parseM3u.
// Para URL usa core/Http. Retorna ok=false com `error` em falha.
ParseResult loadPlaylist(const std::string& source, const std::string& playlistId);

// Heurística TV x Rádio: grupo/nome com "radio"/"rádio", ou URL terminando
// em .aac/.mp3 (áudio puro) => Radio. Todo o resto => Tv.
models::ChannelType guessType(const models::Channel& channel);

} // namespace dfiptv::parser
