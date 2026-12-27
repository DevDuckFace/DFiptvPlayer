#pragma once
// CAMADA: UI. Como a legenda aparece: quebra das linhas, faixa fixa da Grade e caixa
// sobre o vídeo. O texto vem pronto da SubtitleService.

#include "subtitles/SubtitleService.h"
#include "ui/SubtitleFlow.h"

#include <imgui.h>

#include <string>
#include <vector>

namespace dfiptv::ui {

class SubtitleView {
public:
    // O que mostrar agora para o canal selecionado ("" = nenhum). `behind`: parte da fala ficou sem legenda.
    void update(const subtitles::SubtitleService::Status& status, const subtitles::Caption& caption, const std::string& channelId, bool playing, bool behind,
                const char* notice = nullptr);   // `notice`: aviso no lugar dos outros, enquanto não há fala

    // Faixa da Grade: altura fixa, sempre com lugar para duas linhas. A fala corre por elas
    // (SubtitleFlow) e começa sempre no mesmo lugar, para nenhuma palavra andar de lado.
    static float stripHeight(float areaHeight);
    void drawStrip(ImVec2 size);

    // Caixa sobre o vídeo, centrada, com a base em `bottom` (tela). Retorna o retângulo
    // que ela ocupa, para recortar a janela do vídeo; vazio se não há o que mostrar.
    struct Box { ImVec2 min, max; float rounding = 0.0f; bool empty() const { return max.x <= min.x; } };
    Box drawOverlay(ImVec2 videoMin, ImVec2 videoMax, float bottom);

private:
    enum class Tone { Speech, Info, Error };
    struct Span { std::size_t from = 0, to = 0; };

    void breakLines(float line, float maxW);
    bool ready(float line, float maxW);          // as letras das linhas atuais já podem ser desenhadas
    void drawLines(ImVec2 center, float line);   // centradas em volta de `center`
    float width() const;
    void drawFlow(ImVec2 min, ImVec2 max, float line);

    std::string       m_text;                    // o que deveria aparecer
    Tone              m_tone = Tone::Info;
    std::string       m_channelId;
    uint64_t          m_cue = 0;
    bool              m_heard = false;           // já houve fala neste canal
    std::string       m_previous;                // última linha da fala anterior, que fica em cima da nova
    double            m_changedAt = 0.0;
    double            m_preparingSince = 0.0;
    double            m_spokenAt = 0.0;          // última vez com fala na tela, ou troca de canal

    std::string       m_broken;                  // texto a que as quebras se referem
    std::vector<Span> m_spans;
    float             m_line = 0.0f, m_maxW = 0.0f;

    struct Shown { std::string text; float width = 0.0f; };
    std::vector<Shown> m_shown;                  // no máximo duas
    float              m_shownLine = 0.0f;
    Tone               m_shownTone = Tone::Info;

    SubtitleFlow             m_flow;
    std::vector<std::string> m_flowShown;        // o que está desenhado: só troca com as letras prontas
    std::string              m_flowOut;          // a linha que está saindo por cima
    int                      m_flowScrolls = 0;
    double                   m_flowSlideAt = -1.0, m_flowDrawnAt = -1.0;
};

} // namespace dfiptv::ui
