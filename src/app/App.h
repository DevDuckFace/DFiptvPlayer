#pragma once
#include "app/WindowChrome.h"
#include "ui/Fonts.h"

#include <functional>
#include <mutex>
#include <vector>

struct GLFWwindow;

namespace dfiptv {

namespace ui { class MainView; }

// Dono da janela principal: GLFW + OpenGL 3.3 + Dear ImGui, barra de título
// própria e o loop de quadros. Não conhece playlists nem VLC: delega o conteúdo
// para ui::MainView, e a fila de trabalho para post()/runAsync().
class App {
public:
    App();
    ~App();

    bool init();
    int  run();
    void shutdown();

    // Tela cheia da janela principal (sem bordas, cobrindo o monitor atual).
    void setWindowFullscreen(bool on) { m_chrome.setFullscreen(on); }
    bool windowFullscreen() const { return m_chrome.fullscreen(); }

    // Thread da UI: executa `fn` no início do próximo quadro.
    void post(std::function<void()> fn);
    // Thread de fundo: executa `work` fora da UI (ex.: baixar uma playlist).
    void runAsync(std::function<void()> work);

    void* nativeWindowHandle() const;   // HWND, usado pelo player (VLC)

private:
    void drawFrame();
    void drawTitleBar();
    void drainTasks();
    void applyPendingScale();
    void reloadFonts();

    GLFWwindow*          m_window = nullptr;
    WindowChrome         m_chrome;
    ui::FontSet          m_fonts;
    ui::MainView*        m_mainView = nullptr;
    bool                 m_running  = false;
    float                m_scale = 1.0f;          // escala do Windows (1.25 = 125%)
    float                m_pendingScale = 0.0f;   // > 0: aplicar no próximo quadro
    bool                 m_scaleForced = false;

    std::mutex                        m_taskMutex;
    std::vector<std::function<void()>> m_tasks;
};

} // namespace dfiptv
