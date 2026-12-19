#pragma once
#include <string>

namespace dfiptv::models {

// Tipo do canal. Definido pelo parser (heurística em M3uParser::guessType);
// o usuário pode sobrescrever depois, se a UI oferecer isso.
enum class ChannelType { Tv, Radio };

// Uma entrada de #EXTINF + URL de uma playlist M3U/M3U8.
struct Channel {
    std::string id;          // estável: hash de (playlistId + url); usado em favoritos
    std::string name;        // texto após a vírgula do #EXTINF (ou tvg-name)
    std::string url;         // URL ou caminho de reprodução (HLS, DASH, HTTP, RTSP, UDP, RTMP, arquivo)
    std::string logo;        // tvg-logo ("" quando ausente)
    std::string group;       // group-title ("" => "Sem categoria")
    std::string tvgId;       // tvg-id (opcional, para EPG futuro)
    ChannelType type = ChannelType::Tv;
    std::string playlistId;  // playlist de origem
    std::string userAgent;   // #EXTVLCOPT:http-user-agent ("" => padrão)
    std::string referrer;    // #EXTVLCOPT:http-referrer ("" => nenhum)
};

} // namespace dfiptv::models
