#pragma once
// O desenho da legenda: fundo e letras num bitmap com transparência, igual em todo lugar.
// Na faixa da Grade e na amostra ele vira uma textura; sobre o vídeo, uma janela em camadas,
// porque a janela nativa do vídeo cobre tudo o que o ImGui desenha. Só thread de UI.

#include "ui/ScriptText.h"

#include <imgui.h>

#include <cstdint>
#include <vector>

namespace dfiptv::ui {

class CaptionCanvas {
public:
    void reset(int w, int h, ImU32 fill, float rounding);
    // Só as linhas entre `top` e `bottom` são pintadas: a legenda sobe por trás da borda.
    void text(const CaptionLine& line, int x, int y, ImU32 color, float opacity, int top, int bottom);

    int width() const { return m_w; }
    int height() const { return m_h; }
    const std::vector<uint32_t>& pixels() const { return m_px; }   // BGRA, já multiplicado pelo alfa

private:
    void blend(const std::vector<uint8_t>& mask, const CaptionLine& line, int x, int y, ImU32 color, float opacity, int top, int bottom);

    int m_w = 0, m_h = 0;
    std::vector<uint32_t> m_px;
};

class CaptionTexture {
public:
    void upload(const CaptionCanvas& canvas);
    void draw(ImDrawList* dl, ImVec2 at) const;

private:
    unsigned m_id = 0;
    int      m_w = 0, m_h = 0;
};

// Janela filha da principal, ao lado da do vídeo: anda, minimiza e é coberta junto com ela.
// Desabilitada e transparente ao mouse, como a do vídeo: o clique chega à principal.
class CaptionLayer {
public:
    // `x`, `y`: na área de cliente da janela principal. `changed`: o desenho é outro.
    void show(void* parent, const CaptionCanvas& canvas, int x, int y, bool changed);
    void hide();

private:
    void* m_hwnd = nullptr;
    int   m_x = 0, m_y = 0;
    bool  m_visible = false;
};

} // namespace dfiptv::ui
