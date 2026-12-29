#pragma once
// Config > Legendas > Aparência: letra, tamanho, cor e fundo da legenda, com uma amostra que muda na hora.

#include "ui/SubtitleView.h"

namespace dfiptv::ui {

class SubtitleLook {
public:
    bool draw(SubtitleStyle& style);   // verdadeiro quando a pessoa mudou algo

private:
    bool           m_open = false;
    SubtitleSample m_sample;
};

} // namespace dfiptv::ui
