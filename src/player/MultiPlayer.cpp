#include "player/MultiPlayer.h"
#include "core/Log.h"

#include <algorithm>
#include <cmath>

namespace dfiptv::player {

namespace {

using Clock = std::chrono::steady_clock;

// Espera antes de reconectar: 2, 4, 8, 16 e depois 30 segundos.
std::chrono::seconds retryDelay(int attempts) {
    static const int steps[] = {2, 4, 8, 16, 30};
    const int idx = std::clamp(attempts, 0, 4);
    return std::chrono::seconds(steps[idx]);
}

// Um stream preso em Opening/Buffering por mais que isso e tratado como queda.
constexpr auto kStallLimit = std::chrono::seconds(25);

bool isDead(VlcPlayer::State s) {
    return s == VlcPlayer::State::Error || s == VlcPlayer::State::Ended ||
           s == VlcPlayer::State::Stopped;
}

} // namespace

MultiPlayer::MultiPlayer(void* parentHwnd) : m_parent(parentHwnd) {}

MultiPlayer::~MultiPlayer() { closeAll(); }

MultiPlayer::Entry* MultiPlayer::find(const std::string& id) {
    for (auto& e : m_players)
        if (e->channel.id == id) return e.get();
    return nullptr;
}

const MultiPlayer::Entry* MultiPlayer::find(const std::string& id) const {
    for (const auto& e : m_players)
        if (e->channel.id == id) return e.get();
    return nullptr;
}

bool MultiPlayer::open(const models::Channel& channel) {
    if (find(channel.id)) {
        // Mesmo canal ja aberto: so passa a ser o selecionado.
        m_selected = channel.id;
        return true;
    }

    auto entry = std::make_unique<Entry>();
    entry->channel = channel;
    entry->volume  = 80;
    entry->options.title      = channel.name;
    entry->options.userAgent  = channel.userAgent;   // #EXTVLCOPT:http-user-agent
    entry->options.httpReferrer = channel.referrer;  // #EXTVLCOPT:http-referrer
    entry->options.volume     = entry->volume;
    entry->options.lowLatency = true;
    entry->options.maxHeight  = 0;   // ajustado logo abaixo, conforme layout e contagem
    entry->player = std::make_unique<VlcPlayer>();

    if (!entry->player->attach(m_parent)) {
        m_lastError = entry->player->lastError().empty()
                          ? std::string("nao foi possivel iniciar o player")
                          : entry->player->lastError();
        LOG_E("MultiPlayer::open: " + m_lastError);
        return false;
    }

    // Qualidade inicial: o novo canal vira o selecionado e a contagem ja inclui ele.
    entry->options.maxHeight = (m_layout == Layout::Tabs || m_players.size() + 1 <= 1) ? 0 : 480;

    // Falha de rede aqui nao e erro fatal: o tile fica aberto e a reconexao
    // tenta de novo em tick().
    if (!entry->player->play(channel.url, entry->options)) {
        entry->error = entry->player->lastError();
        m_players.push_back(std::move(entry));
        scheduleRetry(*m_players.back(), "falha ao abrir");
    } else {
        m_players.push_back(std::move(entry));
    }

    m_selected = channel.id;
    layoutCells();
    LOG_I("MultiPlayer: opened " + channel.name);
    return true;
}

void MultiPlayer::close(const std::string& channelId) {
    auto it = std::find_if(m_players.begin(), m_players.end(),
                           [&](const std::unique_ptr<Entry>& e) { return e->channel.id == channelId; });
    if (it == m_players.end()) return;

    // Destruir o VlcPlayer para o decoder (bloqueante, por isso quem chama
    // deve estar fora de hot paths da UI quando possivel).
    (*it)->player->stop();
    m_players.erase(it);

    if (m_selected == channelId)
        m_selected = m_players.empty() ? std::string() : m_players.front()->channel.id;
    layoutCells();
}

void MultiPlayer::closeAll() {
    m_selected.clear();
    m_players.clear();   // ~VlcPlayer para e libera cada player
}

bool MultiPlayer::isOpen(const std::string& channelId) const {
    return find(channelId) != nullptr;
}

std::vector<std::string> MultiPlayer::openIds() const {
    std::vector<std::string> ids;
    ids.reserve(m_players.size());
    for (const auto& e : m_players) ids.push_back(e->channel.id);
    return ids;
}

bool MultiPlayer::select(const std::string& channelId) {
    if (!find(channelId)) return false;
    m_selected = channelId;
    return true;
}

std::string MultiPlayer::selectedId() const { return m_selected; }

bool MultiPlayer::setVolume(const std::string& channelId, int volume) {
    Entry* e = find(channelId);
    if (!e) return false;
    e->volume = std::clamp(volume, 0, 200);
    e->player->setVolume(e->volume);
    return true;
}

bool MultiPlayer::setMuted(const std::string& channelId, bool muted) {
    Entry* e = find(channelId);
    if (!e) return false;
    e->muted = muted;
    return true;
}

void* MultiPlayer::hwndOf(const std::string& channelId) const {
    const Entry* e = find(channelId);
    return e ? e->player->surfaceHandle() : nullptr;
}

bool MultiPlayer::muted(const std::string& channelId) const {
    const Entry* e = find(channelId);
    return e && e->muted;
}

int MultiPlayer::volume(const std::string& channelId) const {
    const Entry* e = find(channelId);
    return e ? e->volume : 0;
}

std::string MultiPlayer::cellAt(int x, int y) const {
    for (const auto& up : m_players) {
        const Entry& e = *up;
        if (m_layout == Layout::Tabs && e.channel.id != m_selected) continue;
        if (x >= e.x && x < e.x + e.w && y >= e.y && y < e.y + e.h) return e.channel.id;
    }
    return std::string();
}

std::string MultiPlayer::handleClick(int x, int y) {
    const std::string id = cellAt(x, y);
    if (id.empty()) return id;
    select(id);
    m_lastClicked = id;
    if (m_onClick) m_onClick(id);
    return id;
}

bool MultiPlayer::handleWheel(int x, int y, int wheelDelta, int step) {
    const std::string id = cellAt(x, y);
    if (id.empty()) return false;
    const int notches = wheelDelta / 120;
    if (notches == 0) return true;
    setVolume(id, volume(id) + notches * step);
    return true;
}

bool MultiPlayer::reload(const std::string& channelId) {
    Entry* e = find(channelId);
    if (!e) return false;
    e->retryPending = false;
    e->reconnects   = 0;
    e->stalledSince = {};
    e->error.clear();
    if (!e->player->play(e->channel.url, e->options)) {
        e->error = e->player->lastError();
        scheduleRetry(*e, "falha ao reiniciar");
        return false;
    }
    LOG_I("MultiPlayer: reload " + e->channel.name);
    return true;
}

void MultiPlayer::place(int x, int y, int width, int height) {
    m_x = x;
    m_y = y;
    m_w = std::max(1, width);
    m_h = std::max(1, height);
}

void MultiPlayer::layoutCells() {
    if (m_players.empty()) return;

    if (m_selected.empty() || !find(m_selected))
        m_selected = m_players.front()->channel.id;

    if (m_layout == Layout::Tabs) {
        // Uma aba por vez: todos ocupam a area; so o selecionado e visivel.
        for (auto& e : m_players) {
            e->x = m_x; e->y = m_y; e->w = m_w; e->h = m_h;
        }
        return;
    }

    // Grade quadrada: cols = ceil(sqrt(n)), linhas = ceil(n / cols).
    const int n    = static_cast<int>(m_players.size());
    const int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n))));
    const int rows = (n + cols - 1) / cols;
    const int cw   = m_w / cols;
    const int ch   = m_h / rows;
    constexpr int gap = 2;

    for (int i = 0; i < n; ++i) {
        Entry& e = *m_players[i];
        const int r = i / cols;
        const int c = i % cols;
        e.x = m_x + c * cw + gap / 2;
        e.y = m_y + r * ch + gap / 2;
        e.w = std::max(1, cw - gap);
        e.h = std::max(1, ch - gap);
    }
}

void MultiPlayer::scheduleRetry(Entry& e, const char* reason) {
    if (e.retryPending) return;
    e.retryPending = true;
    e.retryAt = Clock::now() + retryDelay(e.reconnects);
    e.error = std::string(reason) + " - nova tentativa em " +
              std::to_string(retryDelay(e.reconnects).count()) + " s";
    LOG_W("MultiPlayer: " + e.channel.name + ": " + e.error);
}

void MultiPlayer::reconnect(Entry& e) {
    e.retryPending = false;
    e.stalledSince = {};
    ++e.reconnects;
    if (!e.player->play(e.channel.url, e.options)) {
        e.error = e.player->lastError();
        scheduleRetry(e, "falha ao reconectar");
        return;
    }
    LOG_I("MultiPlayer: reconnecting " + e.channel.name + " (try " +
          std::to_string(e.reconnects) + ")");
}

int MultiPlayer::desiredMaxHeight(const Entry& e) const {
    constexpr int kLowQualityHeight = 480;
    if (m_layout == Layout::Tabs)
        return e.channel.id == m_selected ? 0 : kLowQualityHeight;
    return m_players.size() > 1 ? kLowQualityHeight : 0;
}

void MultiPlayer::tick() {
    layoutCells();
    const auto now = Clock::now();

    for (auto& up : m_players) {
        Entry& e = *up;
        const VlcPlayer::State st = e.player->state();

        // --- saude da conexao ------------------------------------------------
        if (st == VlcPlayer::State::Playing) {
            e.reconnects   = 0;
            e.error.clear();
            e.stalledSince = {};
        }

        if (st == VlcPlayer::State::Opening || st == VlcPlayer::State::Buffering) {
            if (e.stalledSince == std::chrono::steady_clock::time_point{})
                e.stalledSince = now;
            else if (now - e.stalledSince > kStallLimit && !e.retryPending)
                scheduleRetry(e, "stream travado");
        } else {
            e.stalledSince = {};
        }

        if (isDead(st) && !e.retryPending)
            scheduleRetry(e, "stream caiu");

        if (e.retryPending && now >= e.retryAt)
            reconnect(e);

        // --- audio: so o selecionado ------------------------------------------
        // setAudioEnabled e idempotente e e barato; repetir por quadro cobre o
        // caso em que a faixa de audio ainda nao existe no primeiro quadro.
        const bool isSelected = (e.channel.id == m_selected);
        // Mudo por libVLC: quem nao e o selecionado (ou esta mutado) fica sem som,
        // mas a faixa continua tocando. Reaplicado a cada quadro, cobre faixa que aparece depois.
        e.player->setAudioEnabled(isSelected && !e.muted);

        // Qualidade: Grade com mais de um canal = baixa (480p); canal sozinho
        // ou selecionado em Abas = melhor qualidade. Reabre so este player.
        const int want = desiredMaxHeight(e);
        if (e.options.maxHeight != want) {
            e.options.maxHeight = want;
            e.options.volume    = e.volume;
            e.stalledSince      = {};
            e.player->play(e.channel.url, e.options);
        }

        // --- video: grade mostra tudo; abas so decodifica o selecionado --------
        const bool inView = (m_layout == Layout::Grid) || isSelected;
        e.player->setVideoEnabled(inView);

        // --- superficie: so aparece quando ha video de fato ---------------------
        // Radio (sem faixa de video) mostra o overlay de nome/logo da UI, que
        // ficaria escondido atras de uma janela filha.
        e.player->setBounds(e.x, e.y, e.w, e.h);
        e.player->setVisible(m_visible && inView && e.player->hasVideo());

        // --- volume ------------------------------------------------------------
        // O volume do libVLC no Windows e do processo: so o selecionado aplica o
        // seu volume. Se todos aplicassem, os players brigariam pelo mesmo valor.
        if (isSelected) e.player->syncAudio();
    }
}

std::vector<MultiPlayer::Status> MultiPlayer::status() const {
    std::vector<Status> out;
    out.reserve(m_players.size());
    for (const auto& up : m_players) {
        const Entry& e = *up;
        Status s;
        s.id         = e.channel.id;
        s.name       = e.channel.name;
        s.logo       = e.channel.logo;
        s.type       = e.channel.type;
        s.state      = e.player->state();
        s.hasVideo   = e.player->hasVideo();
        s.playing    = e.player->playing();
        s.audioTracks = e.player->audioTrackCount();
        s.audioMuted  = e.player->audioDisabled();
        s.maxHeight   = e.options.maxHeight;
        s.selected   = (e.channel.id == m_selected);
        s.volume     = e.volume;
        s.reconnects = e.reconnects;
        s.error      = e.error;
        s.x = e.x; s.y = e.y; s.width = e.w; s.height = e.h;
        out.push_back(std::move(s));
    }
    return out;
}

} // namespace dfiptv::player
