#pragma once
#include "models/Channel.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dfiptv::models {

// Metadados de uma playlist salva. Os canais ficam em `channels` apenas
// enquanto a playlist está carregada na memória; no arquivo JSON só vão os
// metadados e a origem, e os canais são reparseados ao abrir o app.
struct Playlist {
    std::string id;          // gerado na criação (ex.: hex aleatório)
    std::string name;        // nome exibido (padrão: nome do arquivo ou host da URL)
    std::string source;      // caminho local ou URL http(s)
    bool        isUrl = false;
    ChannelType type = ChannelType::Tv; // TV ou Rádio (escolhido na criação)
    int64_t     addedAt = 0; // unix seconds
    std::vector<Channel> channels;
};

} // namespace dfiptv::models
