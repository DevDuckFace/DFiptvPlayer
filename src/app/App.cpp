#include "app/App.h"
#include "core/Log.h"
#include "core/Util.h"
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

#include <chrono>
#include <string>
#include <thread>

namespace dfiptv {
namespace {

constexpr int kTitleBarHeight = 38;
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

    m_window = glfwCreateWindow(kStartWidth, kStartHeight, "DF IPTV Player", nullptr, nullptr);
    if (!m_window) {
        LOG_E("cannot create window");
        glfwTerminate();
        return false;
    }
    glfwMakeContextCurrent(m_window);
    glfwSwapInterval(0);   // o loop se controla com DwmFlush()
    glfwSetWindowSizeLimits(m_window, 900, 560, GLFW_DONT_CARE, GLFW_DONT_CARE);

    HWND hwnd = glfwGetWin32Window(m_window);
    applyDarkTitleBar(hwnd);

    m_chrome.setCaptionHeight(kTitleBarHeight);
    m_chrome.install(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ui::applyTheme();
    m_fonts = ui::loadFonts(1.0f);

    ImGui_ImplGlfw_InitForOpenGL(m_window, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    m_mainView = new ui::MainView(*this);

    LOG_I("DFiptvPlayer started");
    m_running = true;
    return true;
}

void App::shutdown() {
    if (!m_window) return;
    delete m_mainView;
    m_mainView = nullptr;

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    m_chrome.uninstall();
    glfwDestroyWindow(m_window);
    m_window = nullptr;
    glfwTerminate();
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
void App::drawFrame() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    drawTitleBar();
    if (m_mainView) m_mainView->draw();

    ImGui::End();
}

void App::drawTitleBar() {
    const float height = (float)kTitleBarHeight;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(ui::col::kPanel));
    ImGui::BeginChild("##titlebar", ImVec2(0, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImGui::SetCursorPos(ImVec2(12.0f, (height - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::PushFont(m_fonts.medium);
    ImGui::TextUnformatted("DFiptvPlayer");
    ImGui::PopFont();

    // Três botões à direita: minimizar, maximizar/restaurar, fechar (desenhados à mão).
    const float buttonW = 46.0f;
    const float startX = ImGui::GetWindowWidth() - buttonW * 3.0f;
    auto windowButton = [&](int index, bool close) -> bool {
        ImGui::SetCursorPos(ImVec2(startX + buttonW * index, 0.0f));
        ImGui::PushID(index);
        const bool clicked = ImGui::InvisibleButton("##wb", ImVec2(buttonW, height));
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        if (hovered) dl->AddRectFilled(a, b, close ? IM_COL32(200, 50, 50, 255) : ui::col::kCardHover);
        const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        const float r = 5.0f;
        const ImU32 fg = ui::col::kText;
        if (index == 0) {
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), fg, 1.3f);
        } else if (index == 1) {
            if (m_chrome.maximized()) {
                dl->AddRect(ImVec2(c.x - r + 2, c.y - r), ImVec2(c.x + r + 2, c.y + r - 2), fg, 0.0f, 0, 1.3f);
                dl->AddRectFilled(ImVec2(c.x - r, c.y - r + 2), ImVec2(c.x + r - 2, c.y + r), ui::col::kPanel);
                dl->AddRect(ImVec2(c.x - r, c.y - r + 2), ImVec2(c.x + r - 2, c.y + r), fg, 0.0f, 0, 1.3f);
            } else {
                dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), fg, 0.0f, 0, 1.3f);
            }
        } else {
            dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), fg, 1.3f);
            dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), fg, 1.3f);
        }
        ImGui::PopID();
        return clicked;
    };
    if (windowButton(0, false)) m_chrome.minimize();
    if (windowButton(1, false)) m_chrome.toggleMaximize();
    if (windowButton(2, true)) m_chrome.close();

    // Botões da barra: o clique tem de chegar à UI, não virar arrastar da legenda.
    m_chrome.setBlockDrag(ImGui::IsAnyItemHovered());

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace dfiptv
