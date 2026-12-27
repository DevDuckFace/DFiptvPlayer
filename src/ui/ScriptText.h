#pragma once
// Nomes em escritas que o atlas do ImGui não tem ou não sabe montar: chinês,
// japonês, coreano, árabe, hebraico, tailandês, hindi... O DirectWrite do Windows
// escolhe a fonte, junta as letras e trata a direita-para-esquerda; o resultado
// vira uma textura guardada em cache. Só é carregado quando um nome precisa.
// Use pelas funções de texto de Theme.h; só thread de UI.

#include <imgui.h>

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
// Legendas: qualquer altura de linha, semibold, sempre pelo DirectWrite.
const ShapedText& shapedLine(float lineHeight, const char* text);
float lineWidth(float lineHeight, const char* text, const char* end);   // só mede, sem criar textura
void drawShaped(ImDrawList* dl, const ShapedText& t, ImVec2 pos, ImU32 color);

// Uma vez por quadro, antes do NewFrame: solta as texturas que saíram da tela.
void shapedTextNewFrame();

} // namespace dfiptv::ui
