#include "app/App.h"
#include "core/Log.h"
#include "core/Util.h"
#include "ui/Args.h"
#include "ui/Fonts.h"
#include "ui/ScriptText.h"
#include "ui/MainView.h"
#include "ui/Theme.h"
#include "ui/TextureCache.h"

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>

namespace dfiptv {
namespace {

// Medidas lógicas (100%); a escala do Windows entra em App::init.
constexpr int kTitleBarHeight = 36;
constexpr int kStartWidth     = 1280;
constexpr int kStartHeight    = 800;

void glfwErrorCallback(int code, const char* description) {
    LOG_E("GLFW error " + std::to_string(code) + ": " + (description ? description : ""));
}

// Windows 10 2004+ honours this to darken the title bar and window border.
void applyDarkTitleBar(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
}

} // namespace

App::App()  = default;
App::~App() { shutdown(); }

// ---------------------------------------------------------------------------
// Ciclo de vida
// ---------------------------------------------------------------------------
bool App::init() {
    glfwSetErrorCallback(glfwErrorCallback);
    if (!glfwInit()) {
        LOG_E("glfwInit failed");
        return false;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);

    // Escala do monitor principal; muda sozinha se a janela for para outro.
    float sx = 1.0f, sy = 1.0f;
    if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) glfwGetMonitorContentScale(mon, &sx, &sy);
    const std::string forced = ui::argValue(L"--ui-scale");
    m_scale = forced.empty() ? sx : (float)std::atof(forced.c_str());
    m_scaleForced = !forced.empty();

    int width = (int)(kStartWidth * m_scale), height = (int)(kStartHeight * m_scale);
    if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) {
        int x = 0, y = 0, w = 0, h = 0;
        glfwGetMonitorWorkarea(mon, &x, &y, &w, &h);
        if (w > 0) width = std::min(width, w);
        if (h > 0) height = std::min(height, h);
    }
    // --test-window LxA: tamanho exato, invisível, sem tomar o foco.
    const std::string testSize = ui::argValue(L"--test-window");
    const std::size_t sep = testSize.find('x');
    const bool test = sep != std::string::npos;
    if (test) {
        width  = std::atoi(testSize.c_str());
        height = std::atoi(testSize.c_str() + sep + 1);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    }

    ui::perfMark("antes da janela");
    m_window = glfwCreateWindow(width, height, "DF IPTV Player", nullptr, nullptr);
    if (!m_window) {
        LOG_E("cannot create window");
        glfwTerminate();
        return false;
    }
    glfwMakeContextCurrent(m_window);
    glfwSwapInterval(0);   // o loop se controla com DwmFlush()
    if (!test) glfwSetWindowSizeLimits(m_window, (int)(820 * m_scale), (int)(520 * m_scale), GLFW_DONT_CARE, GLFW_DONT_CARE);
    glfwSetWindowUserPointer(m_window, this);
    glfwSetWindowContentScaleCallback(m_window, [](GLFWwindow* w, float x, float) {
        auto* app = static_cast<App*>(glfwGetWindowUserPointer(w));
        if (!app->m_scaleForced) app->m_pendingScale = x;
    });

    ui::perfMark("janela criada");
    HWND hwnd = glfwGetWin32Window(m_window);
    applyDarkTitleBar(hwnd);

    m_chrome.setCaptionHeight((int)(kTitleBarHeight * m_scale));
    m_chrome.install(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ui::applyTheme(m_scale);
    ui::MainView::applySavedLanguage();
    m_fonts = ui::loadFonts(m_scale);

    // Em teste o mouse e o teclado reais não entram; só os cliques simulados.
    ImGui_ImplGlfw_InitForOpenGL(m_window, !test);
    ImGui_ImplOpenGL3_Init("#version 330");

    ui::perfMark("fontes e OpenGL");
    m_mainView = new ui::MainView(*this);
    ui::perfMark("telas criadas");

    if (test) {
        // Camuflada pelo DWM: renderiza inteira, mas não aparece para o usuário.
        BOOL cloak = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
        RECT outer{}, client{};
        SetWindowPos(hwnd, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        GetWindowRect(hwnd, &outer);
        GetClientRect(hwnd, &client);
        SetWindowPos(hwnd, nullptr, 0, 0, width + (outer.right - outer.left) - client.right,
                     height + (outer.bottom - outer.top) - client.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    LOG_I("DFiptvPlayer started");
    m_running = true;
    return true;
}

void App::shutdown() {
    if (!m_window) return;
    glfwHideWindow(m_window);   // some na hora; o resto termina sem a pessoa esperar
    delete m_mainView;
    m_mainView = nullptr;
    m_chrome.uninstall();
    // A janela e o OpenGL ficam para o Windows liberar: o processo termina logo em
    // seguida, e desmontar milhares de texturas no driver chegou a levar 16 s.
    m_window = nullptr;
    LOG_I("shut down cleanly");
}

int App::run() {
    while (m_running && !glfwWindowShouldClose(m_window)) {
        glfwPollEvents();

        if (glfwGetWindowAttrib(m_window, GLFW_ICONIFIED)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            continue;
        }

        drainTasks();
        ui::TextureCache::get().processCompleted();
        ui::shapedTextNewFrame();
        if (m_pendingScale > 0.0f) applyPendingScale();
        else if (ui::fontsNeedReload()) reloadFonts();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        drawFrame();

        ImGui::Render();
        int w = 0, h = 0;
        glfwGetFramebufferSize(m_window, &w, &h);
        glViewport(0, 0, w, h);
        ImVec4 bg = ImGui::ColorConvertU32ToFloat4(ui::col::kBg);
        glClearColor(bg.x, bg.y, bg.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        glfwSwapBuffers(m_window);
        if (FAILED(DwmFlush())) std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Trabalho assíncrono
// ---------------------------------------------------------------------------
void App::runAsync(std::function<void()> work) {
    std::thread([work = std::move(work)]() {
        try {
            work();
        } catch (const std::exception& e) {
            LOG_E(std::string("background task threw: ") + e.what());
        }
    }).detach();
}

void App::post(std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_tasks.push_back(std::move(fn));
    }
    glfwPostEmptyEvent();
}

void App::drainTasks() {
    std::vector<std::function<void()>> tasks;
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        tasks.swap(m_tasks);
    }
    for (auto& fn : tasks) {
        try { fn(); }
        catch (const std::exception& e) { LOG_E(std::string("ui task threw: ") + e.what()); }
    }
}

void* App::nativeWindowHandle() const {
    return m_window ? (void*)glfwGetWin32Window(m_window) : nullptr;
}

// ---------------------------------------------------------------------------
// Quadro
// ---------------------------------------------------------------------------
// A janela foi para um monitor com outra escala: refaz medidas e fontes.
void App::applyPendingScale() {
    m_scale = m_pendingScale;
    m_pendingScale = 0.0f;
    ui::applyTheme(m_scale);
    reloadFonts();
    m_chrome.setCaptionHeight((int)(kTitleBarHeight * m_scale));
}

void App::reloadFonts() {
    m_fonts = ui::loadFonts(m_scale);
    ImGui_ImplOpenGL3_DestroyFontsTexture();
    ImGui_ImplOpenGL3_CreateFontsTexture();
}

void App::drawFrame() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);

    // Em tela cheia só o vídeo aparece.
    if (!m_chrome.fullscreen()) drawTitleBar();
    if (m_mainView) m_mainView->draw();

    ImGui::End();
}

// Barra de título: nome discreto e os três botões da janela, desenhados à mão.
void App::drawTitleBar() {
    const float height = ui::S((float)kTitleBarHeight);
    const float buttonW = ui::S(46);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), ui::col::kPanel);

    ImFont* f = m_fonts.small_;
    dl->AddText(f, f->FontSize, ImVec2(p.x + ui::S(16), std::floor(p.y + (height - f->FontSize) * 0.5f)),
                ui::col::kTextDim, "DF IPTV Player");

    bool overButton = false;
    enum { Min, Max, Close };
    auto windowButton = [&](int kind) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + width - buttonW * (3 - kind), p.y));
        ImGui::PushID(kind);
        const bool clicked = ImGui::InvisibleButton("##wb", ImVec2(buttonW, height));
        const bool hovered = ImGui::IsItemHovered();
        overButton |= hovered || ImGui::IsItemActive();
        const float t = ui::animate(ImGui::GetItemID(), hovered);
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        dl->AddRectFilled(a, b, ui::mixColor(ui::col::kPanel, kind == Close ? IM_COL32(200, 50, 50, 255) : ui::col::kCardHover, t));
        const ImVec2 c(std::floor((a.x + b.x) * 0.5f) + 0.5f, std::floor((a.y + b.y) * 0.5f) + 0.5f);
        const float r = ui::S(5), th = std::max(1.0f, 1.2f * ui::uiScale());
        const ImU32 ink = ui::col::kText;
        if (kind == Min) {
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), ink, th);
        } else if (kind == Max && m_chrome.maximized()) {
            const float o = ui::S(2);
            dl->AddPolyline(std::array<ImVec2, 5>{ImVec2(c.x - r + o, c.y - r + o), ImVec2(c.x - r + o, c.y - r), ImVec2(c.x + r, c.y - r),
                                                  ImVec2(c.x + r, c.y + r - o), ImVec2(c.x + r - o, c.y + r - o)}.data(), 5, ink, 0, th);
            dl->AddRect(ImVec2(c.x - r, c.y - r + o), ImVec2(c.x + r - o, c.y + r), ink, 0, 0, th);
        } else if (kind == Max) {
            dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), ink, 0, 0, th);
        } else {
            dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), ink, th);
            dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), ink, th);
        }
        ImGui::PopID();
        return clicked;
    };
    if (windowButton(Min)) m_chrome.minimize();
    if (windowButton(Max)) m_chrome.toggleMaximize();
    if (windowButton(Close)) m_chrome.close();

    // Sobre um botão, o clique vai para a interface em vez de arrastar a janela.
    m_chrome.setBlockDrag(overButton);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + height));
}

} // namespace dfiptv
