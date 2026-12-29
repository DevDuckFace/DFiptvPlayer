#pragma once
// Config > Legendas > Modelos: quem ouve a fala. O padrão (na placa de vídeo) ou o TinyASR (no
// processador), que baixa um pacote por grupo de idiomas, sempre por um clique da pessoa.
// Só desenha e repassa os cliques: quem baixa, testa e guarda é o SubtitleService.

#include "subtitles/SubtitleService.h"

#include <string>

namespace dfiptv::ui {

std::string fileSize(uint64_t bytes);   // "36 MB", "1,4 GB"

class SubtitleSpeech {
public:
    // Todo quadro, com a Config aberta ou não: passa a usar o que acabou de ser baixado para isso.
    void tick(subtitles::SubtitleService& service);
    // Verdadeiro quando a escolha na tela é o padrão, que tem os controles dele.
    bool draw(subtitles::SubtitleService& service, bool busy);
    // O que já foi baixado, com o espaço ocupado e como apagar. Também no padrão: só lá dá para apagar tudo.
    void drawInstalled(subtitles::SubtitleService& service, const subtitles::TinyStatus& tiny, bool busy);
    // O que dizer no lugar da legenda; "" = nada.
    static std::string notice(const subtitles::TinyStatus& tiny);

private:
    void drawPicker(subtitles::SubtitleService& service, const subtitles::TinyStatus& tiny, const std::string& language);
    void drawProgress(subtitles::SubtitleService& service, const subtitles::TinyStatus& tiny);
    void drawDownload(subtitles::SubtitleService& service, const subtitles::TinyStatus& tiny, const std::string& language);
    void drawAll(subtitles::SubtitleService& service, const subtitles::TinyStatus& tiny, const std::string& language, bool busy);

    int         m_view = -1;      // 0 padrão, 1 TinyASR, -1 o que está em uso
    std::string m_language;       // escolhido, mas ainda não baixado; "" = o do serviço
    std::string m_useAfter;       // passa a usar este quando o download terminar
    char        m_search[64] = "";
    bool        m_open = false;   // a lista do que já foi baixado
    std::string m_remove;         // pacote na confirmação; "" = todos
};

} // namespace dfiptv::ui
