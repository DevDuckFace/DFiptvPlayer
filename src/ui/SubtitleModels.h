#pragma once
// Config > Legendas > Modelos: trocar os modelos de tradução e de fala por arquivos do computador
// e atualizar o llama.cpp. Fica fechado até a pessoa abrir, ou até haver algo a avisar.
// Só desenha e repassa os cliques: quem confere, testa e guarda é o SubtitleService.

#include "subtitles/SubtitleService.h"
#include "ui/SubtitleSpeech.h"

#include <string>

namespace dfiptv { class App; }

namespace dfiptv::ui {

class SubtitleModels {
public:
    void tick(subtitles::SubtitleService& service) { m_speech.tick(service); }   // todo quadro
    // `target`: idioma da legenda, por extenso.
    void draw(subtitles::SubtitleService& service, App& app, const char* target);

private:
    void drawModel(subtitles::SubtitleService& service, subtitles::ModelKind kind, App& app, const char* target, bool busy);
    void drawRuntime(subtitles::SubtitleService& service, bool busy);

    SubtitleSpeech m_speech;
    bool        m_open = false;
    std::string m_alert;   // o aviso que já abriu o grupo sozinho: fechado pela pessoa, não abre de novo
};

} // namespace dfiptv::ui
