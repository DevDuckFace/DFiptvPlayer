#pragma once
// Nomes em escritas que o atlas do ImGui não tem ou não sabe montar: chinês,
// japonês, coreano, árabe, hebraico, tailandês, hindi... O DirectWrite do Windows
// escolhe a fonte, junta as letras e trata a direita-para-esquerda; o resultado
// vira uma textura guardada em cache. Só é carregado quando um nome precisa.
// Use pelas funções de texto de Theme.h; só thread de UI.

#include <imgui.h>

#include <cstdint>
#include <string>
#include <vector>

namespace dfiptv::ui {

// O texto tem alguma letra que o ImGui não desenharia direito com esta fonte?
bool needsShaping(ImFont* font, const char* text, const char* end);

struct ShapedText {
    ImTextureID texture{};       // 0 = ainda não pronto (limite de tempo por quadro)
    ImVec2      texSize;         // tamanho da textura
    float       pad = 0.0f;      // folga em volta do texto, dentro da textura
    float       width = 0.0f, height = 0.0f;
    bool        cut = false;     // não coube em maxW
};
// `wrap`: quebra em linhas de até maxW; sem ele, uma linha com reticências.
const ShapedText& shapedText(ImFont* font, const char* text, const char* end, float maxW, bool wrap);
void drawShaped(ImDrawList* dl, const ShapedText& t, ImVec2 pos, ImU32 color);

// Uma linha de legenda, em qualquer fonte do Windows e altura: só a cobertura, a cor entra no CaptionCanvas.
struct CaptionFont {
    const char* family = "Segoe UI";
    bool        bold = true;       // na Segoe UI, a semibold
    bool        outline = false;
};
struct CaptionLine {
    bool ready = false;            // falso: ficou para um dos próximos quadros (limite de tempo)
    int  w = 0, h = 0, pad = 0;    // tamanho das máscaras, com a folga em volta do texto
    int  width = 0;                // só o texto
    std::vector<uint8_t> ink, edge;
};
const CaptionLine& captionLine(const CaptionFont& font, float lineHeight, const std::string& text);
float captionWidth(const CaptionFont& font, float lineHeight, const std::string& text);   // só mede

// Uma vez por quadro, antes do NewFrame: solta as texturas que saíram da tela.
void shapedTextNewFrame();

} // namespace dfiptv::ui
