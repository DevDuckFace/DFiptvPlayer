#pragma once
// CAMADA: UI. Como a legenda aparece: a fala em duas linhas corridas, numa faixa
// fixa na Grade e numa caixa sobre o vídeo nas Abas e na tela cheia. O texto vem pronto da SubtitleService.

#include "subtitles/SubtitleService.h"
#include "ui/CaptionCanvas.h"
#include "ui/SubtitleFlow.h"
#include "ui/SubtitleStyle.h"

#include <imgui.h>

#include <string>
#include <vector>

namespace dfiptv::ui {

class SubtitleView {
public:
    // O que mostrar agora para o canal selecionado ("" = nenhum). `behind`: parte da fala ficou sem legenda.
    void update(const subtitles::SubtitleService::Status& status, const subtitles::Caption& caption, const std::string& channelId, bool playing, bool behind,
                const char* notice = nullptr);   // `notice`: aviso no lugar dos outros, enquanto não há fala

    void setStyle(const SubtitleStyle& style) { m_style = style; }   // só a fala; os avisos têm a letra do app

    // Faixa da Grade: altura fixa, sempre com lugar para duas linhas. A fala corre por elas
    // (SubtitleFlow) e começa sempre no mesmo lugar, para nenhuma palavra andar de lado.
    float stripHeight(float areaHeight) const;
    void drawStrip(ImVec2 size);

    // A mesma fala numa caixa sobre o vídeo, com a base em `bottom` (tela): largura e altura
    // fixas enquanto há fala. Aparece em `finish`, numa janela por cima da do vídeo.
    void drawOverlay(ImVec2 videoMin, ImVec2 videoMax, float bottom);
    void finish(void* window, bool visible);   // no fim do quadro; esconde a caixa se ninguém a desenhou

private:
    enum class Tone { Speech, Info, Error };

    // Pintam em m_canvas. Verdadeiro se o desenho mudou.
    bool paintFlow(int w, int h, float line, float maxW, float rounding);
    bool paintNotice(const std::vector<std::string>& lines, int w, int h, float line, ImU32 fill, float rounding);
    const std::vector<std::string>& noticeLines(float line, float maxW);

    std::string       m_text;                    // o que deveria aparecer
    Tone              m_tone = Tone::Info;
    std::string       m_channelId;
    uint64_t          m_cue = 0;
    bool              m_heard = false;           // já houve fala neste canal
    double            m_changedAt = 0.0;
    double            m_preparingSince = 0.0;
    double            m_spokenAt = 0.0;          // última vez com fala na tela, ou troca de canal

    SubtitleStyle            m_style;
    SubtitleFlow             m_flow;
    std::vector<std::string> m_flowShown;        // o que está desenhado: só troca com as letras prontas
    std::string              m_flowOut;          // a linha que está saindo por cima
    std::string              m_flowLook;         // letra e altura a que as linhas se referem
    int                      m_flowScrolls = 0;
    double                   m_flowSlideAt = -1.0, m_flowDrawnAt = -1.0;

    std::string              m_noticeKey;
    std::vector<std::string> m_notice;

    CaptionCanvas  m_canvas;
    std::string    m_painted;                    // o que está em m_canvas
    bool           m_onStrip = false;            // m_canvas é da faixa, não da caixa
    CaptionTexture m_strip;
    CaptionLayer   m_layer;
    struct { int x = 0, y = 0; bool wanted = false, stale = true; } m_overlay;
};

// A amostra da Config: a legenda parada sobre uma paisagem.
class SubtitleSample {
public:
    void draw(const SubtitleStyle& style, const char* text, float width);

private:
    CaptionCanvas  m_canvas;
    CaptionTexture m_texture;
    std::string    m_key;
};

} // namespace dfiptv::ui
