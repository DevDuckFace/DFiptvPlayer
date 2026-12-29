#include "ui/SubtitleView.h"
#include "ui/AppState.h"
#include "ui/ScriptText.h"
#include "core/Util.h"
#include "ui/Theme.h"

#include <imgui_internal.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <set>
#include <unordered_map>

namespace dfiptv::ui {

namespace {

constexpr double kCorrectionPause = 0.35;   // segundos entre correções da mesma fala
constexpr float  kMaxLineToHeight = 24.0f;  // avisos: linhas compridas cansam, melhor duas
constexpr float  kFlowLineToHeight = 30.0f; // a fala: mais larga, para subir menos vezes
constexpr double kSlide = 0.18;             // segundos que a linha leva para subir
constexpr double kLongPrepare = 4.0;        // segundos; depois disso, explica a demora
constexpr double kBehindAfter = 2.0;   // sem fala na tela por este tempo, vale avisar que ela está se perdendo
constexpr CaptionFont kNoticeFont{};

bool ideographic(unsigned c) {
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF);
}
bool oneOf(unsigned c, const wchar_t* set) { return c && c < 0x10000 && std::wcschr(set, static_cast<wchar_t>(c)); }
bool closes(unsigned c) { return oneOf(c, L"、。，．・！？：；）］｝」』】》〉”’…,.!?:;)]}»%"); }
bool opens(unsigned c)  { return oneOf(c, L"（［｛「『【《〈“‘([{«¿¡"); }
bool pauses(unsigned c) { return oneOf(c, L"、。，．！？：；…,.!?:;—–"); }

// Começos de palavra em chinês e japonês, que não usam espaços: vêm do dicionário do Windows
// (icu.dll, Windows 10 1903 em diante). Sem ele, vazio: só a pontuação orienta a quebra.
std::set<std::size_t> wordStarts(const std::string& text) {
    using Open = void* (*)(int, const char*, const wchar_t*, int32_t, int*);
    using Next = int32_t (*)(void*);
    using Close = void (*)(void*);
    static const HMODULE icu = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const auto open = icu ? reinterpret_cast<Open>(GetProcAddress(icu, "ubrk_open")) : nullptr;
    static const auto next = icu ? reinterpret_cast<Next>(GetProcAddress(icu, "ubrk_next")) : nullptr;
    static const auto close = icu ? reinterpret_cast<Close>(GetProcAddress(icu, "ubrk_close")) : nullptr;
    std::set<std::size_t> out;
    if (!open || !next || !close) return out;
    const std::wstring wide = util::widen(text);
    int error = 0;
    void* it = open(1 /* UBRK_WORD */, "zh", wide.c_str(), static_cast<int32_t>(wide.size()), &error);
    if (!it || error > 0) return out;
    std::size_t bytes = 0;
    int32_t from = 0;
    for (int32_t to = next(it); to > 0; to = next(it)) {
        bytes += util::narrow(wide.substr(from, to - from)).size();
        out.insert(bytes);
        from = to;
    }
    close(it);
    return out;
}

// Onde a linha pode acabar. `to`: fim da linha; `next`: começo da seguinte; `cost`: quanto incomoda.
struct Break { std::size_t to, next; float cost; };

std::vector<Break> breaksIn(const std::string& text, std::size_t from) {
    std::vector<Break> out;
    const char *begin = text.c_str(), *end = begin + text.size();
    unsigned prev = 0;
    std::set<std::size_t> words;
    bool looked = false;
    std::size_t word = from;   // começo da palavra atual
    for (const char* p = begin + from; p < end;) {
        unsigned c = 0;
        const int n = ImTextCharFromUtf8(&c, p, end);
        const std::size_t at = static_cast<std::size_t>(p - begin);
        if (c == ' ') {
            if (at > from && prev != ' ') {
                // Depois da pontuação é o melhor lugar; depois de artigo ou preposição, o pior.
                const int letters = ImTextCountCharsFromUtf8(begin + word, p);
                const bool dash = p + n < end && (static_cast<unsigned char>(p[n]) == 0xE2 || p[n] == '-');
                out.push_back({at, at + n, pauses(prev) ? 0.0f : dash || letters > 3 ? 0.12f : 0.30f});
            }
            word = at + n;
        } else if (prev && prev != ' ' && (ideographic(c) || ideographic(prev)) && !closes(c) && !opens(prev)) {
            if (!looked) { words = wordStarts(text); looked = true; }
            out.push_back({at, at, pauses(prev) ? 0.0f : words.empty() || words.count(at) ? 0.40f : 1.0f});
            word = at;
        }
        prev = c;
        p += n;
    }
    return out;
}

} // namespace

void SubtitleView::update(const subtitles::SubtitleService::Status& status, const subtitles::Caption& caption,
                          const std::string& channelId, bool playing, bool behind, const char* notice) {
    using State = subtitles::SubtitleService::State;
    if (channelId != m_channelId) {   // outro canal: a fala do anterior some já
        m_channelId = channelId;
        m_heard = false;
        m_spokenAt = ImGui::GetTime();
        m_cue = 0;
        m_text.clear();
        m_flow.clear();
        m_flowShown.clear();
        m_flowSlideAt = -1.0;
    }
    std::string text;
    Tone tone = Tone::Info;
    uint64_t cue = 0;
    if (status.state != State::Preparing) m_preparingSince = ImGui::GetTime();
    if (status.state == State::Error) {
        text = tr(status.errorKey.c_str());
        tone = Tone::Error;
    } else if (notice && *notice && (status.state != State::Listening || caption.text.empty())) {
        text = notice;
    } else if (status.state == State::Preparing) {
        text = tr(ImGui::GetTime() - m_preparingSince < kLongPrepare ? "subs.preparing" : "subs.preparing_long");
    } else if (status.state == State::Listening && !caption.text.empty()) {
        text = caption.text;
        tone = Tone::Speech;
        cue = caption.phrase;
        m_heard = true;
        m_spokenAt = ImGui::GetTime();
    } else if (status.state == State::Listening && playing && behind && ImGui::GetTime() - m_spokenAt >= kBehindAfter) {
        text = tr("subs.behind");
    } else if (status.state == State::Listening && playing && !m_heard) {
        text = tr("subs.listening");
    }
    if (text == m_text && tone == m_tone && cue == m_cue) return;
    // Correção no meio da mesma fala espera um pouco; o que só acrescenta entra na hora.
    const bool grows = text.size() >= m_text.size() && text.compare(0, m_text.size(), m_text) == 0;
    const double now = ImGui::GetTime();
    if (tone == Tone::Speech && m_tone == tone && cue == m_cue && !grows && now - m_changedAt < kCorrectionPause) return;
    m_text = std::move(text);
    m_tone = tone;
    m_cue = cue;
    m_changedAt = now;
    if (tone == Tone::Speech) m_flow.speech(cue, m_text);
    else m_flow.silence(now);
}

namespace {

// Enquanto uma linha espera a hora de subir, as mesmas contas voltam a cada quadro: guarda as respostas.
SubtitleFlow::Text measure(const CaptionFont& font, float line) {
    static std::unordered_map<std::string, float> widths;
    static std::unordered_map<std::string, std::vector<SubtitleFlow::Break>> breaks;
    if (widths.size() > 2000) widths.clear();
    if (breaks.size() > 50) breaks.clear();
    SubtitleFlow::Text t;
    t.width = [font, line](const std::string& s) {
        const auto [it, fresh] = widths.try_emplace(std::string(font.family) + (font.bold ? "b" : "r") + std::to_string(static_cast<int>(line)) + '|' + s);
        if (fresh) it->second = captionWidth(font, line, s);
        return it->second;
    };
    t.breaks = [](const std::string& s, std::size_t from) {
        const auto [it, fresh] = breaks.try_emplace(std::to_string(from) + '|' + s);
        if (fresh)
            for (const Break& b : breaksIn(s, from)) it->second.push_back({b.to, b.next, b.cost < 1.0f});
        return it->second;
    };
    return t;
}

CaptionFont fontOf(const SubtitleStyle& s) { return {s.family(), s.bold, s.outline()}; }

std::string styleKey(const SubtitleStyle& s) {
    std::string k;
    for (const int v : {s.font, static_cast<int>(s.bold), s.size, s.color, s.background}) k += std::to_string(v) + ',';
    return k;
}

float stripLine(float areaHeight, const SubtitleStyle& style) {
    const float line = std::clamp(areaHeight * 0.062f, S(26), S(36)) * style.scale();
    return std::floor(std::min(line, (areaHeight * 0.34f - S(14)) * 0.5f));   // na janela pequena, os vídeos vêm primeiro
}

} // namespace

float SubtitleView::stripHeight(float areaHeight) const { return stripLine(areaHeight, m_style) * 2.0f + S(14); }

void SubtitleView::drawStrip(ImVec2 size) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    if (!m_onStrip) m_painted.clear();   // m_canvas tem o desenho da caixa
    const int w = static_cast<int>(size.x), h = static_cast<int>(size.y);
    const float full = std::floor((size.y - S(14)) * 0.5f);
    bool changed = false;
    // Um aviso entra no lugar da fala; sem aviso, a última fala ainda fica o tempo de ler.
    if (m_tone == Tone::Speech || m_text.empty()) {
        const float maxW = std::floor(std::min(size.x - S(32), full * kFlowLineToHeight));
        changed = paintFlow(w, h, full, maxW, S(6));
    } else {
        const float line = std::min(std::floor(full / m_style.scale()), S(26));
        const std::vector<std::string>& lines = noticeLines(line, std::min(size.x - S(32), line * kMaxLineToHeight));
        changed = paintNotice(lines, w, h, line, m_style.fill(), S(6));
    }
    if (changed) m_strip.upload(m_canvas);
    m_onStrip = true;
    m_strip.draw(ImGui::GetWindowDrawList(), ImVec2(std::floor(p.x), std::floor(p.y)));
}

void SubtitleView::drawOverlay(ImVec2 videoMin, ImVec2 videoMax, float bottom) {
    const float h = videoMax.y - videoMin.y, w = videoMax.x - videoMin.x;
    const float full = std::clamp(h * 0.056f, S(26), S(64));
    const bool flow = m_tone == Tone::Speech || m_text.empty();
    if (m_onStrip) m_painted.clear();
    m_onStrip = false;
    const float line = std::floor(flow ? std::min(full * m_style.scale(), h * 0.16f) : std::min(full * 0.8f, S(32)));
    const ImVec2 pad(std::floor(line * 0.5f), std::floor(line * 0.22f));
    const float room = std::min(w * 0.86f, line * (flow ? kFlowLineToHeight : kMaxLineToHeight)) - pad.x * 2;
    int bw = 0, bh = 0;
    bool changed = false;
    if (flow) {   // enquanto há fala a caixa não muda de tamanho nem de lugar
        bw = static_cast<int>(room + pad.x * 2);
        bh = static_cast<int>(line * 2 + pad.y * 2);
        changed = paintFlow(bw, bh, line, std::floor(room), S(8));
        if (m_flowShown.empty()) return;
    } else {
        const std::vector<std::string>& lines = noticeLines(line, room);
        float widest = 0.0f;
        for (const auto& l : lines) widest = std::max(widest, captionWidth(kNoticeFont, line, l));
        bw = static_cast<int>(widest + pad.x * 2);
        bh = static_cast<int>(line * static_cast<float>(lines.size()) + pad.y * 2);
        changed = paintNotice(lines, bw, bh, line, SubtitleStyle::kFill[SubtitleStyle::Black], S(8));
    }
    const ImVec2 vp = ImGui::GetMainViewport()->Pos;
    m_overlay = {static_cast<int>((videoMin.x + videoMax.x - bw) * 0.5f - vp.x), static_cast<int>(bottom - bh - vp.y), true, changed || m_overlay.stale};
}

void SubtitleView::finish(void* window, bool visible) {
    if (visible && m_overlay.wanted) {
        m_layer.show(window, m_canvas, m_overlay.x, m_overlay.y, m_overlay.stale);
        m_overlay.stale = false;
    } else {
        m_layer.hide();
    }
    m_overlay.wanted = false;
}

// Troca o que está na tela só quando as letras novas estão prontas: nunca pisca vazio.
bool SubtitleView::paintFlow(int w, int h, float line, float maxW, float rounding) {
    const double now = ImGui::GetTime();
    const CaptionFont font = fontOf(m_style);
    const std::string look = styleKey(m_style) + std::to_string(static_cast<int>(line));
    if (now - m_flowDrawnAt > 0.5) {   // a legenda estava escondida: recomeça da fala atual
        m_flow.clear();
        m_flowShown.clear();
        if (m_tone == Tone::Speech) m_flow.speech(m_cue, m_text);
    } else if (look != m_flowLook) {
        m_flow.relayout();             // outra letra ou outro tamanho
    }
    m_flowLook = look;
    m_flowDrawnAt = now;
    m_flow.step(now, maxW, measure(font, line));

    bool complete = true, changed = m_flow.lines().size() != m_flowShown.size();
    for (std::size_t i = 0; i < m_flow.lines().size(); ++i) {
        complete &= captionLine(font, line, m_flow.lines()[i].text).ready;
        changed = changed || m_flow.lines()[i].text != m_flowShown[i];
    }
    if (changed && complete) {
        if (m_flow.scrolls() != m_flowScrolls && !m_flowShown.empty()) {
            m_flowOut = m_flowShown.front();
            m_flowSlideAt = now;
        }
        m_flowScrolls = m_flow.scrolls();
        m_flowShown.clear();
        for (const auto& l : m_flow.lines()) m_flowShown.push_back(l.text);
    }

    const float t = m_flowSlideAt < 0.0 ? 1.0f : std::min(1.0f, static_cast<float>((now - m_flowSlideAt) / kSlide));
    const int rest = static_cast<int>(std::lround((1.0f - t) * (1.0f - t) * line));   // quanto falta subir
    std::string key = "f" + look + '|' + std::to_string(w) + 'x' + std::to_string(h) + '|' + std::to_string(t < 1.0f ? t : 1.0f) + '|';
    for (const auto& s : m_flowShown) {
        complete &= captionLine(font, line, s).ready;
        key += s + '\n';
    }
    if (key == m_painted || (!complete && !m_painted.empty())) return false;
    m_painted = std::move(key);
    m_canvas.reset(w, h, m_style.fill(), rounding);
    const int step = static_cast<int>(line), x = static_cast<int>((w - maxW) * 0.5f), top = h / 2 - step, up = static_cast<int>(S(1));
    const int spill = m_style.outline() ? static_cast<int>(line * 0.1f) : 0;   // o contorno passa um pouco da linha
    if (t < 1.0f) m_canvas.text(captionLine(font, line, m_flowOut), x, top - step + rest - up, m_style.ink(), 1.0f - t, top - spill, top + step * 2 + 2);
    for (std::size_t i = 0; i < m_flowShown.size(); ++i)
        m_canvas.text(captionLine(font, line, m_flowShown[i]), x, top + step * static_cast<int>(i) + rest - up, m_style.ink(), 1.0f, top - spill, top + step * 2 + 2 + spill);
    return true;
}

// Um aviso, em até duas linhas parecidas.
const std::vector<std::string>& SubtitleView::noticeLines(float line, float maxW) {
    m_flow.clear();
    m_flowShown.clear();
    const std::string key = m_text + '|' + std::to_string(line) + '|' + std::to_string(maxW);
    if (key == m_noticeKey) return m_notice;
    m_noticeKey = key;
    m_notice = {m_text};
    const float whole = captionWidth(kNoticeFont, line, m_text);
    if (whole <= maxW) return m_notice;
    float best = 0.0f;
    for (const Break& b : breaksIn(m_text, 0)) {
        const float w = captionWidth(kNoticeFont, line, m_text.substr(0, b.to));
        if (w > maxW) break;
        const float cost = b.cost + std::fabs(w - (whole - w)) / maxW + (whole - w > maxW ? 4.0f : 0.0f);
        if (m_notice.size() == 2 && cost >= best) continue;
        best = cost;
        m_notice = {m_text.substr(0, b.to), m_text.substr(b.next)};
    }
    return m_notice;
}

bool SubtitleView::paintNotice(const std::vector<std::string>& lines, int w, int h, float line, ImU32 fill, float rounding) {
    std::string key = "n" + std::to_string(static_cast<int>(m_tone)) + '|' + std::to_string(w) + 'x' + std::to_string(h) + '|' + std::to_string(line) + '|' + std::to_string(fill) + '|';
    bool complete = true;
    for (const auto& s : lines) {
        complete &= captionLine(kNoticeFont, line, s).ready;
        key += s + '\n';
    }
    if (key == m_painted || (!complete && !m_painted.empty())) return false;
    m_painted = std::move(key);
    m_canvas.reset(w, h, fill, rounding);
    float y = (static_cast<float>(h) - line * static_cast<float>(lines.size())) * 0.5f - S(1);
    for (const auto& s : lines) {
        const CaptionLine& l = captionLine(kNoticeFont, line, s);
        m_canvas.text(l, (w - l.width) / 2, static_cast<int>(y), m_tone == Tone::Error ? col::kError : col::kTextDim, 1.0f, 0, h);
        y += line;
    }
    return true;
}

void SubtitleSample::draw(const SubtitleStyle& style, const char* text, float width) {
    const float line = std::floor(S(26) * style.scale());
    const ImVec2 size(std::floor(width), std::floor(S(26) * SubtitleStyle::kScale[3]) * 2.0f + S(40));   // a altura não muda com o tamanho da letra
    const ImVec2 p = ImGui::GetCursorScreenPos(), e(p.x + size.x, p.y + size.y);
    ImGui::Dummy(size);
    // Uma paisagem clara por trás: é nela que se vê a transparência e o contorno.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p, e, true);
    const float ground = p.y + size.y * 0.62f;
    dl->AddRectFilledMultiColor(p, ImVec2(e.x, ground), IM_COL32(70, 132, 196, 255), IM_COL32(110, 168, 214, 255), IM_COL32(222, 214, 190, 255), IM_COL32(196, 208, 212, 255));
    dl->AddCircleFilled(ImVec2(p.x + size.x * 0.82f, p.y + size.y * 0.30f), S(18), IM_COL32(255, 240, 196, 255));
    dl->AddTriangleFilled(ImVec2(p.x + size.x * 0.02f, ground), ImVec2(p.x + size.x * 0.24f, p.y + size.y * 0.16f), ImVec2(p.x + size.x * 0.50f, ground), IM_COL32(92, 116, 138, 255));
    dl->AddTriangleFilled(ImVec2(p.x + size.x * 0.32f, ground), ImVec2(p.x + size.x * 0.56f, p.y + size.y * 0.30f), ImVec2(p.x + size.x * 0.80f, ground), IM_COL32(120, 142, 156, 255));
    dl->AddRectFilledMultiColor(ImVec2(p.x, ground), e, IM_COL32(98, 142, 84, 255), IM_COL32(128, 160, 92, 255), IM_COL32(74, 110, 66, 255), IM_COL32(60, 96, 60, 255));

    const ImVec2 pad(std::floor(line * 0.5f), std::floor(line * 0.22f));
    const int w = static_cast<int>(size.x - S(24)), h = static_cast<int>(line * 2 + pad.y * 2);
    const std::string key = styleKey(style) + std::to_string(w) + '|' + std::to_string(line) + text;
    if (key != m_key) {
        const CaptionFont font = fontOf(style);
        SubtitleFlow flow;
        flow.speech(1, text);
        flow.step(0.0, static_cast<float>(w) - pad.x * 2, measure(font, line));
        bool complete = true;
        for (const auto& l : flow.lines()) complete &= captionLine(font, line, l.text).ready;
        if (complete) {
            m_canvas.reset(w, h, style.fill(), S(8));
            int y = static_cast<int>(pad.y - S(1));
            for (const auto& l : flow.lines()) {
                m_canvas.text(captionLine(font, line, l.text), static_cast<int>(pad.x), y, style.ink(), 1.0f, 0, h);
                y += static_cast<int>(line);
            }
            m_texture.upload(m_canvas);
            m_key = key;
        }
    }
    m_texture.draw(dl, ImVec2(std::floor(p.x + S(12)), std::floor(e.y - S(12) - static_cast<float>(m_canvas.height()))));
    dl->PopClipRect();
}

} // namespace dfiptv::ui
