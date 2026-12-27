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

namespace dfiptv::ui {

namespace {

constexpr double kCorrectionPause = 0.35;   // segundos entre correções da mesma fala
constexpr float  kMaxLineToHeight = 24.0f;  // linhas compridas cansam: melhor duas
constexpr float  kFlowLineToHeight = 30.0f; // na faixa da Grade: mais larga, para subir menos vezes
constexpr double kSlide = 0.18;             // segundos que a linha leva para subir
constexpr double kLongPrepare = 4.0;        // segundos; depois disso, explica a demora
constexpr double kBehindAfter = 2.0;   // sem fala na tela por este tempo, vale avisar que ela está se perdendo
constexpr ImU32  kBoxColor = IM_COL32(9, 11, 15, 255);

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

// O motor às vezes passa o fim de uma fala para o começo da seguinte: tira de `old` o que `fresh` repete.
std::string withoutRepeat(const std::string& old, const std::string& fresh) {
    for (std::size_t at = 0; at < old.size();) {
        const std::size_t n = old.size() - at;
        if (fresh.compare(0, n, old, at, n) == 0 && (fresh.size() == n || fresh[n] == ' ' || pauses(static_cast<unsigned char>(fresh[n]))))
            return old.substr(0, at ? at - 1 : 0);
        const std::size_t space = old.find(' ', at);
        if (space == std::string::npos) break;
        at = space + 1;
    }
    return old;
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
        m_previous.clear();
        m_shown.clear();
        m_spans.clear();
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
    // Entrou outra fala: a última linha da anterior sobe, e dá tempo de terminar de ler.
    if (tone != Tone::Speech) m_previous.clear();
    else if (cue == m_cue) m_previous = withoutRepeat(m_previous, text);
    else {
        m_previous.clear();
        if (m_tone == Tone::Speech)
            for (std::size_t i = m_shown.size(); i > 0 && m_previous.empty(); --i) m_previous = withoutRepeat(m_shown[i - 1].text, text);
    }
    if (tone != m_tone || cue != m_cue) m_spans.clear();
    m_text = std::move(text);
    m_tone = tone;
    m_cue = cue;
    m_changedAt = now;
    if (tone == Tone::Speech) m_flow.speech(cue, m_text);
    else m_flow.silence(now);
}

// As quebras já feitas ficam enquanto a linha delas não mudar: numa fala que cresce, só a
// última linha se mexe.
void SubtitleView::breakLines(float line, float maxW) {
    if (line != m_line || maxW != m_maxW) m_spans.clear();
    else if (m_text == m_broken && !m_spans.empty()) return;
    m_line = line;
    m_maxW = maxW;
    std::vector<Span> spans;
    std::size_t from = 0;
    // Fala que cresce ou se corrige: a linha enche até o fim, e o que já foi escrito não muda de lugar.
    const bool growing = !m_spans.empty();
    for (std::size_t i = 0; i + 1 < m_spans.size(); ++i) {
        const Span s = m_spans[i];
        const std::size_t next = m_spans[i + 1].from;
        if (next >= m_text.size() || m_text.compare(0, next, m_broken, 0, next) != 0) break;
        spans.push_back(s);
        from = next;
    }
    const auto widthOf = [&](std::size_t a, std::size_t b) { return lineWidth(line, m_text.c_str() + a, m_text.c_str() + b); };
    while (from < m_text.size()) {
        const float whole = widthOf(from, m_text.size());
        if (whole <= maxW) { spans.push_back({from, m_text.size()}); break; }
        // Cabendo em duas linhas, busca duas parecidas; senão, enche esta.
        const std::vector<Break> breaks = breaksIn(m_text, from);
        const bool two = !growing && whole <= maxW * 1.9f;
        const Break* best = nullptr;
        float bestCost = 0.0f;
        for (const Break& b : breaks) {
            const float w = widthOf(from, b.to);
            if (w > maxW) break;
            const float rest = whole - w;
            const float cost = growing ? -w : b.cost + (two ? std::fabs(w - rest) / maxW + (rest > maxW ? 4.0f : 0.0f) : (maxW - w) / maxW * 1.5f);
            if (!best || cost < bestCost) { best = &b; bestCost = cost; }
        }
        if (best) {
            spans.push_back({from, best->to});
            from = best->next;
            continue;
        }
        // Uma palavra maior que a linha: corta entre letras.
        std::size_t to = from;
        const char* base = m_text.c_str();
        while (to < m_text.size()) {
            unsigned c = 0;
            const std::size_t next = to + ImTextCharFromUtf8(&c, base + to, base + m_text.size());
            if (to > from && widthOf(from, next) > maxW) break;
            to = next;
        }
        spans.push_back({from, to});
        from = to;
    }
    m_spans = std::move(spans);
    m_broken = m_text;
}

// Troca o que está na tela só quando as letras novas estão prontas: nunca pisca vazio.
bool SubtitleView::ready(float line, float maxW) {
    if (m_text.empty()) { m_shown.clear(); return false; }
    breakLines(line, maxW);
    std::vector<Shown> next;
    bool complete = true;
    const std::size_t first = m_tone == Tone::Speech && m_spans.size() > 2 ? m_spans.size() - 2 : 0;
    for (std::size_t i = first; i < m_spans.size() && next.size() < 2; ++i) {
        Shown s{m_text.substr(m_spans[i].from, m_spans[i].to - m_spans[i].from)};
        const ShapedText& t = shapedLine(line, s.text.c_str());
        complete &= t.texture != ImTextureID{};
        s.width = t.width;
        next.push_back(std::move(s));
    }
    if (next.size() == 1 && !m_previous.empty()) {
        Shown s{m_previous};
        const ShapedText& t = shapedLine(line, s.text.c_str());
        complete &= t.texture != ImTextureID{};
        s.width = t.width;
        if (s.width <= maxW) next.insert(next.begin(), std::move(s));
    }
    if (complete || m_shown.empty()) {
        m_shown = std::move(next);
        m_shownLine = line;
        m_shownTone = m_tone;
    }
    return !m_shown.empty();
}

float SubtitleView::width() const {
    float w = 0.0f;
    for (const Shown& s : m_shown) w = std::max(w, s.width);
    return w;
}

void SubtitleView::drawLines(ImVec2 center, float line) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 ink = m_shownTone == Tone::Speech ? col::kText : m_shownTone == Tone::Error ? col::kError : col::kTextDim;
    // Na fala a primeira linha fica sempre na mesma altura, haja ou não a segunda.
    float y = center.y - line * (m_shownTone == Tone::Speech ? 1.0f : static_cast<float>(m_shown.size()) * 0.5f);
    for (const Shown& s : m_shown) {
        drawShaped(dl, shapedLine(line, s.text.c_str()), ImVec2(center.x - s.width * 0.5f, y - S(1)), ink);
        y += line;
    }
}

namespace {
float stripLine(float areaHeight) { return std::floor(std::clamp(areaHeight * 0.062f, S(26), S(36))); }
}

float SubtitleView::stripHeight(float areaHeight) { return stripLine(areaHeight) * 2.0f + S(14); }

void SubtitleView::drawStrip(ImVec2 size) {
    const ImVec2 p = ImGui::GetCursorScreenPos(), e(p.x + size.x, p.y + size.y);
    ImGui::GetWindowDrawList()->AddRectFilled(p, e, kBoxColor, S(6));
    ImGui::Dummy(size);
    const float full = std::floor((size.y - S(14)) * 0.5f);
    // Um aviso entra no lugar da fala; sem aviso, a última fala ainda fica o tempo de ler.
    if (m_tone == Tone::Speech || m_text.empty()) { drawFlow(p, e, full); return; }
    m_flow.clear();
    m_flowShown.clear();
    const float line = std::min(full, S(26));
    if (!ready(line, std::min(size.x - S(32), line * kMaxLineToHeight))) return;
    ImGui::PushClipRect(p, e, true);
    drawLines(ImVec2((p.x + e.x) * 0.5f, (p.y + e.y) * 0.5f), m_shownLine);
    ImGui::PopClipRect();
}

void SubtitleView::drawFlow(ImVec2 min, ImVec2 max, float line) {
    const double now = ImGui::GetTime();
    const float maxW = std::floor(std::min(max.x - min.x - S(32), line * kFlowLineToHeight));
    if (now - m_flowDrawnAt > 0.5) {   // a Grade estava escondida: recomeça da fala atual
        m_flow.clear();
        m_flowShown.clear();
        if (m_tone == Tone::Speech) m_flow.speech(m_cue, m_text);
    }
    m_flowDrawnAt = now;
    SubtitleFlow::Text measure;
    measure.width = [&](const std::string& s) { return lineWidth(line, s.c_str(), s.c_str() + s.size()); };
    measure.breaks = [](const std::string& s, std::size_t from) {
        std::vector<SubtitleFlow::Break> out;
        for (const Break& b : breaksIn(s, from)) out.push_back({b.to, b.next, b.cost < 1.0f});
        return out;
    };
    m_flow.step(now, maxW, measure);

    bool complete = true, changed = m_flow.lines().size() != m_flowShown.size();
    for (std::size_t i = 0; i < m_flow.lines().size(); ++i) {
        complete &= shapedLine(line, m_flow.lines()[i].text.c_str()).texture != ImTextureID{};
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
    if (m_flowShown.empty()) return;

    const float t = m_flowSlideAt < 0.0 ? 1.0f : std::min(1.0f, static_cast<float>((now - m_flowSlideAt) / kSlide));
    const float rest = (1.0f - t) * (1.0f - t) * line;   // quanto falta subir
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float x = std::floor((min.x + max.x - maxW) * 0.5f), top = std::floor((min.y + max.y) * 0.5f - line);
    ImGui::PushClipRect(ImVec2(min.x, top), ImVec2(max.x, top + line * 2.0f + S(2)), true);
    if (t < 1.0f) drawShaped(dl, shapedLine(line, m_flowOut.c_str()), ImVec2(x, top - line + rest - S(1)), (col::kText & ~IM_COL32_A_MASK) | (static_cast<ImU32>((1.0f - t) * 255.0f) << IM_COL32_A_SHIFT));
    for (std::size_t i = 0; i < m_flowShown.size(); ++i)
        drawShaped(dl, shapedLine(line, m_flowShown[i].c_str()), ImVec2(x, top + line * static_cast<float>(i) + rest - S(1)), col::kText);
    ImGui::PopClipRect();
}

SubtitleView::Box SubtitleView::drawOverlay(ImVec2 videoMin, ImVec2 videoMax, float bottom) {
    const float h = videoMax.y - videoMin.y, w = videoMax.x - videoMin.x;
    const float full = std::floor(std::clamp(h * 0.056f, S(26), S(64)));
    const float line = m_tone == Tone::Speech ? full : std::floor(std::min(full * 0.8f, S(32)));
    const ImVec2 pad(std::floor(line * 0.5f), std::floor(line * 0.22f));
    if (!ready(line, std::min(w * 0.86f, line * kMaxLineToHeight) - pad.x * 2)) return {};
    // Pixels inteiros e pares: a caixa não treme de lado e coincide com o recorte da janela.
    const float bw = std::ceil(width() * 0.5f) * 2.0f + pad.x * 2, bh = m_shownLine * static_cast<float>(m_shown.size()) + pad.y * 2;
    const float cx = std::floor((videoMin.x + videoMax.x) * 0.5f);
    Box box;
    box.min = ImVec2(cx - std::floor(bw * 0.5f), std::floor(bottom - (m_shownTone == Tone::Speech ? m_shownLine * 2.0f + pad.y * 2 : bh)));
    box.max = ImVec2(box.min.x + bw, box.min.y + bh);
    box.rounding = S(8);
    // Um pixel maior e com cantos menores que o recorte: nenhuma borda clara aparece nele.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(box.min.x - 1, box.min.y - 1), ImVec2(box.max.x + 1, box.max.y + 1), kBoxColor, S(6));
    drawLines(ImVec2(cx, box.min.y + pad.y + m_shownLine * (m_shownTone == Tone::Speech ? 1.0f : static_cast<float>(m_shown.size()) * 0.5f)), m_shownLine);
    return box;
}

} // namespace dfiptv::ui
