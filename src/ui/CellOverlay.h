#pragma once
// CAMADA: UI. Barra de controles de uma célula do player, numa janela Win32 em
// camadas (WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) que fica por cima
// da janela nativa do vídeo, na parte de baixo da célula. Aparece com o mouse e
// some com fade. Os cliques dos botões voltam por callback para a UI.

#include <functional>
#include <string>

namespace dfiptv::ui {

class CellOverlay {
public:
    enum class Action { Audio, Volume, Reload, Close, Fullscreen };
    // `value` é o volume (0..100) quando a ação é Volume; 0 nas demais.
    using Callback = std::function<void(Action action, const std::string& id, int value)>;

    struct State {
        std::string id;
        std::string name;
        int         volume   = 80;
        bool        selected = false;   // tem o áudio
        bool        muted    = false;
        bool        fullscreen = false;   // a célula está em tela cheia (botão vira "sair")
    };

    // `ownerHwnd`: HWND da janela principal (a barra é dona dela, fica acima).
    explicit CellOverlay(void* ownerHwnd);
    ~CellOverlay();
    CellOverlay(const CellOverlay&) = delete;
    CellOverlay& operator=(const CellOverlay&) = delete;

    // Mostra (ou atualiza) a barra no retângulo (clientX, clientY, width, height)
    // em coordenadas do cliente da janela principal. Entra com fade.
    // `scale`: escala do Windows. A barra ocupa os 40 px lógicos de baixo.
    void show(const State& state, int clientX, int clientY, int width, int height, float scale);
    // Sai com fade (~400 ms) e esconde.
    void hide();
    // Esconde sem fade (modal, minimizar, outra seção).
    void hideNow();

    bool        visible() const;
    // Milissegundos desde o último movimento do mouse sobre a barra.
    unsigned long long idleMs() const;
    void setCallback(Callback cb) { m_callback = std::move(cb); }

public:
    struct Impl;   // estado interno (CellOverlay.cpp)

private:
    Impl* m_impl = nullptr;
    Callback m_callback;
};

} // namespace dfiptv::ui
