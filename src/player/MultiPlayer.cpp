#include "player/MultiPlayer.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "player/AudioTap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace dfiptv::player {

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kSwitchWait   = std::chrono::seconds(8);    // sem imagem ate aqui: a troca segue sem esperar
constexpr int  kMaxOpening   = 3;                          // streams abrindo ao mesmo tempo
constexpr int  kMaxFailures  = 5;                          // depois disso: fora do ar
constexpr auto kOpenLimit    = std::chrono::seconds(15);   // abrir demorou mais: falhou
constexpr auto kStallLimit   = std::chrono::seconds(25);   // parado no meio do stream: caiu
constexpr auto kTlsRetryWindow = std::chrono::seconds(12); // recusa de TLS so explica falha logo ao abrir
constexpr auto kStable       = std::chrono::seconds(10);   // tocou isso: zera as falhas

// Espera antes de tentar de novo: 2, 4, 8, 16 s.
std::chrono::seconds retryDelay(int failures) {
    return std::chrono::seconds(1 << std::clamp(failures, 1, 4));
}

bool isDead(VlcPlayer::State s) {
    return s == VlcPlayer::State::Error || s == VlcPlayer::State::Ended ||
           s == VlcPlayer::State::Stopped;
}

// Servidor de uma URL https, sem usuario nem porta, ou "".
std::string httpsHost(const std::string& url) {
    if (url.rfind("https://", 0) != 0) return {};
    std::string host = url.substr(8, url.find_first_of("/?#", 8) - 8);
    if (const size_t at = host.rfind('@'); at != std::string::npos) host.erase(0, at + 1);
    if (const size_t port = host.rfind(':'); port != std::string::npos && host.back() != ']') host.erase(port);
    return host;
}

// So HLS/DASH tem variantes; reabrir um .ts com outro teto nao muda nada.
bool isAdaptive(const std::string& url) {
    return url.find(".m3u8") != std::string::npos || url.find(".mpd") != std::string::npos;
}

// Engasgos: o nivel sobe 1 s por segundo parado e desce 0,1 s por segundo tocando.
// Paradas de ~1 s a cada 10 s (troca de comercial em rede boa) nao acumulam.
constexpr double kStallLimitLevel = 5.0;
constexpr double kStallDrain      = 0.1;
constexpr auto kMaxRaiseWait = std::chrono::minutes(40);
constexpr int  kNetSteps[] = {1080, 720, 480, 360};

int lowerOf(int a, int b) { return a == 0 ? b : b == 0 ? a : std::min(a, b); }   // 0 = sem teto

// Ao abrir algo que nao e HLS o VLC testa se e DASH, pelo libxml, e duas aberturas
// dessas ao mesmo tempo corrompem o heap (ver demuxFor em ThumbnailService.cpp).
constexpr auto kXmlProbeWindow = std::chrono::seconds(2);
bool probesXml(const std::string& url) { return url.find(".m3u8") == std::string::npos; }

// Bitrate que acompanha cada teto de altura. Em 32 canais reais, apertar mais quase nao
// poupava rede e derrubava alguns para 100p.
int kbpsFor(int height) {
    return height == 0 ? 0 : height <= 360 ? 1000 : height <= 480 ? 1500 : height <= 720 ? 3000 : 6000;
}

} // namespace

MultiPlayer::MultiPlayer(void* parentHwnd) : m_parent(parentHwnd) {}

MultiPlayer::~MultiPlayer() {
    setAudioTap(false);
    closeAll();
    std::vector<VlcPlayer*> pending;
    for (auto& p : m_closing) pending.push_back(p.get());
    if (VlcPlayer::waitClosed(pending, 1000)) return;
    // Um stop preso na rede: o worker segue sozinho e morre com o processo. O
    // objeto fica para tras de proposito, porque o destrutor esperaria de novo.
    for (auto& p : m_closing)
        if (!p->closed()) p.release();
}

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

void MultiPlayer::setSelected(const std::string& id) {
    if (id == m_selected) return;
    m_selected = id;
    if (m_audioTap) AudioTap::instance().changeSource(!id.empty());
}

void MultiPlayer::setAudioTap(bool on) {
    if (on == m_audioTap) return;
    m_audioTap = on;
    AudioTap::instance().changeSource(on && !m_selected.empty());
}

bool MultiPlayer::open(const models::Channel& channel) {
    if (Entry* e = find(channel.id)) {
        setSelected(channel.id);
        if (e->offline) reload(channel.id);
        return true;
    }

    auto entry = std::make_unique<Entry>();
    entry->channel = channel;
    entry->options.title        = channel.name;
    entry->options.userAgent    = channel.userAgent;   // #EXTVLCOPT:http-user-agent
    entry->options.httpReferrer = channel.referrer;    // #EXTVLCOPT:http-referrer
    entry->player = std::make_unique<VlcPlayer>();
    // So entra na fila; tick() cria a janela e inicia. Assim abrir N de uma vez
    // nao custa N janelas no mesmo quadro, e a qualidade do primeiro ja
    // considera os N.
    m_players.push_back(std::move(entry));
    setSelected(channel.id);
    return true;
}

void MultiPlayer::retire(std::unique_ptr<Entry> e) {
    e->player->beginClose();
    m_closing.push_back(std::move(e->player));
}

void MultiPlayer::reapClosed() {
    std::erase_if(m_closing, [](const std::unique_ptr<VlcPlayer>& p) { return p->closed(); });
}

void MultiPlayer::close(const std::string& channelId) {
    auto it = std::find_if(m_players.begin(), m_players.end(),
                           [&](const std::unique_ptr<Entry>& e) { return e->channel.id == channelId; });
    if (it == m_players.end()) return;
    retire(std::move(*it));
    m_players.erase(it);
    if (m_selected == channelId)
        setSelected(m_players.empty() ? std::string() : m_players.front()->channel.id);
    layoutCells();
}

void MultiPlayer::closeAll() {
    setSelected("");
    for (auto& e : m_players) retire(std::move(e));
    m_players.clear();
}

int MultiPlayer::activeStreams() const {
    return static_cast<int>(std::count_if(m_players.begin(), m_players.end(),
                                          [](const auto& e) { return !e->offline; }));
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
    setSelected(channelId);
    return true;
}

std::string MultiPlayer::selectedId() const { return m_selected; }

void MultiPlayer::setVolume(int volume) {
    m_volume = std::clamp(volume, 0, 200);
    // Os mudos tambem recebem: quem for selecionado depois ja entra no volume certo.
    for (auto& e : m_players) e->player->setVolume(m_volume);
}

void* MultiPlayer::hwndOf(const std::string& channelId) const {
    const Entry* e = find(channelId);
    return e ? e->player->surfaceHandle() : nullptr;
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

bool MultiPlayer::reload(const std::string& channelId) {
    Entry* e = find(channelId);
    if (!e) return false;
    e->player->stop();
    e->player->log("MultiPlayer: reload " + e->channel.name);
    e->opening = e->retryPending = e->offline = false;
    e->failures = 0;
    e->playingSince = e->stalledSince = {};
    e->netCap = 0;
    e->netChanged = false;
    e->lastRaise = {};
    e->raiseWait = std::chrono::minutes(5);
    e->singleQuality = false;
    e->error.clear();
    e->queued = true;
    return true;
}

void MultiPlayer::place(int x, int y, int width, int height) {
    m_x = x;
    m_y = y;
    m_w = std::max(1, width);
    m_h = std::max(1, height);
}

void MultiPlayer::setCellGap(int px) { m_cellGap = std::max(0, px); }

void MultiPlayer::layoutCells() {
    if (m_players.empty()) return;

    if (m_selected.empty() || !find(m_selected))
        setSelected(m_players.front()->channel.id);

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
    const int gap  = m_cellGap;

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

void MultiPlayer::setLayout(Layout layout) {
    if (layout == m_layout) return;
    m_layout = layout;
    for (auto& e : m_players) e->wantHeight = -1;   // os prazos de qualidade recomecam
}

int MultiPlayer::targetHeight(const Entry& e) const {
    const std::size_t n = m_players.size();
    if (n <= 1 || (m_layout == Layout::Tabs && e.channel.id == m_selected)) return e.netCap;
    // Nao depende de quantos canais ha: mudar o teto reconecta, e o usuario ve uma travada.
    const int grid = m_gridQuality == GridQuality::Low ? 360 : m_gridQuality == GridQuality::Medium ? 480 : 720;
    return lowerOf(grid, e.netCap);
}

void MultiPlayer::setGridQuality(GridQuality quality) {
    if (quality == m_gridQuality) return;
    m_gridQuality = quality;
    for (auto& e : m_players)
        if (isAdaptive(e->channel.url) && targetHeight(*e) != e->options.maxHeight) e->applySetting = true;
}

void MultiPlayer::setDecoder(Decoder decoder) {
    if (decoder == m_decoder) return;
    m_decoder = decoder;
    for (auto& e : m_players) e->applySetting = true;
}

bool MultiPlayer::gpuReleased() const {
    return m_closing.empty() && std::none_of(m_players.begin(), m_players.end(), [](const auto& e) {
        const bool stopped = e->queued || e->offline || e->retryPending;
        return e->player->busy() || (e->options.hwDecode && !stopped);
    });
}

void MultiPlayer::start(Entry& e) {
    const int before    = e.options.maxHeight;
    e.options.maxHeight = targetHeight(e);
    e.options.maxKbps   = kbpsFor(e.options.maxHeight);
    e.options.hwDecode  = m_decoder == Decoder::Gpu;
    // Na grade, com a placa decodificando, mais threads so esperam umas pelas outras.
    e.options.decodeThreads = e.options.hwDecode && e.options.maxHeight > 0 && !e.autoThreads ? 1 : 0;
    e.cpuSince          = {};
    e.applySetting      = false;
    e.loweredFrom       = e.options.maxHeight && (before == 0 || e.options.maxHeight < before)
                              ? e.player->videoHeight() : 0;
    e.options.volume    = m_volume;
    e.raisedByTabs      = m_layout == Layout::Tabs && m_players.size() > 1 && e.channel.id == m_selected;
    e.netChanged        = false;
    e.netSeen           = {};
    e.stallLevel        = 0;
    e.wantHeight        = -1;
    e.queued            = false;
    e.opening           = true;
    e.startedAt         = Clock::now();
    e.playingSince = e.stalledSince = {};
    e.options.avoidFalseStart = !m_defaultTlsHosts.count(httpsHost(e.channel.url));
    e.refusalsAtStart = VlcPlayer::tlsRefusalCount();
    if (!e.player->attach(m_parent)) {
        m_lastError = i18n::msg("player.window_failed");
        fail(e, {"player.retry.window", "nao foi possivel criar a janela de video"}, e.startedAt);
        return;
    }
    e.player->play(e.channel.url, e.options);
}

void MultiPlayer::fail(Entry& e, const Reason& reason, TimePoint now) {
    // Falhou tambem com a negociacao padrao: o problema era outro.
    if (!e.options.avoidFalseStart && now - e.startedAt < kTlsRetryWindow) m_defaultTlsHosts.erase(httpsHost(e.channel.url));
    e.player->stop();   // solta rede e decoder ja, e nao so na proxima tentativa
    e.opening      = false;
    e.playingSince = e.stalledSince = {};
    ++e.failures;
    if (e.player->initFailed()) m_lastError = e.player->lastError();
    if (e.failures >= kMaxFailures) {
        e.offline = true;
        e.error   = i18n::msg("player.offline");
    } else {
        e.retryPending = true;
        e.retryAt      = now + retryDelay(e.failures);
        e.error = i18n::msg(reason.key, retryDelay(e.failures).count());
    }
    e.player->log("MultiPlayer: " + e.channel.name + ": " + reason.log +
                  (e.offline ? " -> fora do ar"
                             : " -> nova tentativa em " + std::to_string(retryDelay(e.failures).count()) + " s"));
}

// Servidor TLS 1.2 que so aceita ECDHE recusa o contorno de VlcPlayer::kNoFalseStart.
// Reabre na hora com o padrao do VLC, sem contar como falha, e lembra do servidor. So
// quando o VLC registrou uma recusa de TLS: canal morto nao ganha tentativa extra.
bool MultiPlayer::retryWithDefaultTls(Entry& e, TimePoint now) {
    if (!e.options.avoidFalseStart || !isDead(e.player->state()) ||
        e.refusalsAtStart == VlcPlayer::tlsRefusalCount() || now - e.startedAt > kTlsRetryWindow) return false;
    const std::string host = httpsHost(e.channel.url);
    if (host.empty()) return false;
    bool refused = false;
    for (const VlcPlayer::TlsRefusal& r : VlcPlayer::tlsRefusalsSince(e.refusalsAtStart)) {
        // Os segmentos podem estar em outro servidor, pedidos por outra thread: a playlist abre
        // e o canal cai logo depois.
        refused |= r.origin == host || r.host == host || !e.opening;
    }
    if (!refused) return false;
    m_defaultTlsHosts.insert(host);
    e.player->log("MultiPlayer: " + e.channel.name + ": " + host + " recusou o TLS; usa a negociacao padrao");
    start(e);
    return true;
}

void MultiPlayer::updateHealth(Entry& e, TimePoint now) {
    if (e.queued || e.offline) return;
    if (e.retryPending) {
        if (now >= e.retryAt) { e.retryPending = false; e.queued = true; }
        return;
    }
    const VlcPlayer::State st = e.player->state();
    if (retryWithDefaultTls(e, now)) return;
    if (isDead(st)) { fail(e, {"player.retry.dropped", "stream caiu"}, now); return; }

    if (st == VlcPlayer::State::Playing) {
        e.opening = false;
        e.error.clear();
        e.stalledSince = {};
        if (e.playingSince == TimePoint{}) e.playingSince = now;
        else if (now - e.playingSince >= kStable) e.failures = 0;
    } else if (st == VlcPlayer::State::Opening || st == VlcPlayer::State::Buffering) {
        if (e.opening) {
            if (now - e.startedAt > kOpenLimit) fail(e, {"player.retry.no_answer", "nao respondeu"}, now);
        } else if (e.stalledSince == TimePoint{}) {
            e.stalledSince = now;
        } else if (now - e.stalledSince > kStallLimit) {
            lowerForNetwork(e, now);
            fail(e, {"player.retry.stalled", "stream travado"}, now);
        }
    } else {
        e.stalledSince = {};
    }
}

void MultiPlayer::lowerForNetwork(Entry& e, TimePoint now) {
    if (!isAdaptive(e.channel.url) || e.singleQuality) return;
    // Parte do que esta na tela: com teto 1080 num canal de 720, cortar para 720 nao mudaria nada.
    const int current = lowerOf(e.options.maxHeight, e.player->videoHeight());
    int next = 0;
    for (int step : kNetSteps)
        if (current == 0 || step < current) { next = step; break; }
    e.lastTrouble = now;
    if (next == 0) return;   // ja esta no menor degrau
    // Subiu ha pouco e engasgou: a rede nao mudou, entao espera o dobro na proxima.
    if (e.lastRaise != TimePoint{} && now - e.lastRaise < std::chrono::minutes(3))
        e.raiseWait = std::min<std::chrono::minutes>(e.raiseWait * 2, kMaxRaiseWait);
    e.netCap     = next;
    e.netChanged = true;
    e.player->log("MultiPlayer: " + e.channel.name + ": rede lenta, teto " + std::to_string(next));
}

void MultiPlayer::updateNetwork(Entry& e, TimePoint now) {
    if (e.playingSince == TimePoint{} || e.netChanged || !isAdaptive(e.channel.url)) return;
    const double dt = e.netSeen == TimePoint{} ? 0.0 : std::chrono::duration<double>(now - e.netSeen).count();
    e.netSeen = now;
    const bool buffering = e.player->state() == VlcPlayer::State::Buffering;
    e.stallLevel = std::max(0.0, e.stallLevel + (buffering ? dt : -kStallDrain * dt));
    if (e.stallLevel >= kStallLimitLevel) {
        e.stallLevel = 0;
        lowerForNetwork(e, now);
        return;
    }

    // Muito tempo sem problema: tenta um degrau acima, so em quem esta a vista.
    const bool inView = m_layout == Layout::Grid || e.channel.id == m_selected;
    if (e.netCap == 0 || !inView || now - std::max(e.lastTrouble, e.lastRaise) < e.raiseWait) return;
    int up = 0;
    for (int step : kNetSteps)
        if (step > e.netCap) up = step;   // o ultimo que serve e o degrau logo acima
    const int before = targetHeight(e);
    e.netCap     = up;
    e.lastRaise  = now;
    e.netChanged = targetHeight(e) != before;
    if (e.netChanged) e.player->log("MultiPlayer: " + e.channel.name + ": rede estavel, tenta teto " + std::to_string(up));
}

void MultiPlayer::startQueued() {
    // Um stop ainda em andamento tambem ocupa vaga: e trabalho do mesmo tipo.
    int opening = 0;
    bool xmlBusy = false;
    for (auto& e : m_players) {
        if (!e->opening && !e->player->busy()) continue;
        ++opening;
        // O teste acontece logo apos a conexao: um servidor lento nao segura os demais.
        xmlBusy |= probesXml(e->channel.url) && Clock::now() - e->startedAt < kXmlProbeWindow;
    }

    if (opening >= kMaxOpening) return;

    // Um inicio por quadro (criar a janela custa ~2 ms). Selecionado primeiro,
    // depois quem falhou menos: canal morto nao atrasa os bons.
    Entry* next = nullptr;
    for (auto& up : m_players) {
        Entry& e = *up;
        if (!e.queued || e.player->busy() || (xmlBusy && probesXml(e.channel.url))) continue;
        if (e.channel.id == m_selected && e.failures == 0) { next = &e; break; }
        if (!next || e.failures < next->failures) next = &e;
    }
    if (next) start(*next);
}

// A placa recusou o formato e a CPU ficou com uma thread so: pouco para imagem grande.
bool MultiPlayer::needsMoreThreads(Entry& e, TimePoint now) {
    const bool inView = m_layout == Layout::Grid || e.channel.id == m_selected;   // escondido nao decodifica
    if (!inView || e.options.decodeThreads != 1 || e.opening || !e.player->hasVideo() || e.player->gpuDecoding() ||
        e.player->videoHeight() <= 480) {
        e.cpuSince = {};
        return false;
    }
    if (e.cpuSince == TimePoint{}) e.cpuSince = now;
    return now - e.cpuSince > std::chrono::seconds(6);   // a placa as vezes so assume ~2 s depois da imagem
}

// Reabre um player por vez quando a qualidade atual esta longe da ideal ha algum
// tempo. As opcoes sao da midia, entao mudar o teto significa reconectar: so
// compensa quando a diferenca e grande ou o usuario pediu para ver aquele canal.
void MultiPlayer::updateQuality(TimePoint now) {
    bool allowed = now - m_lastReopen > std::chrono::seconds(3);
    int busy = 0;
    for (auto& e : m_players) {
        if (e->queued || e->opening || e->player->busy()) allowed = false;
        if (e->switching && (e->player->hasVideo() || e->queued || e->offline || e->retryPending ||
                             now - e->startedAt > kSwitchWait)) e->switching = false;
        // "Tocando" vem antes da imagem: sem esperar por ela, a grade inteira ficava preta.
        if (e->opening || e->player->busy() || e->switching) ++busy;
    }

    // Opcao nova: o canal ouvido troca primeiro.
    const Entry* heard = find(m_selected);
    const bool heardFirst = heard && heard->applySetting && !heard->opening && !heard->player->busy();

    for (auto& up : m_players) {
        Entry& e = *up;
        if (e.loweredFrom > 0 && e.player->hasVideo() && e.player->videoHeight() > 0) {
            // Baixou o teto e veio a mesma altura, acima dele: so ha uma qualidade.
            e.singleQuality = e.player->videoHeight() == e.loweredFrom && e.loweredFrom > e.options.maxHeight;
            e.loweredFrom = 0;
        }
        if (needsMoreThreads(e, now) && busy < 2 && !e.player->busy()) {
            e.autoThreads = true;   // uma vez so: vale enquanto o canal estiver aberto
            e.player->log("MultiPlayer: " + e.channel.name + ": a placa nao aceitou o video; CPU com threads automaticas");
            start(e);
            m_lastReopen = now;
            ++busy;
            allowed = false;
            continue;
        }
        const int have = e.options.maxHeight;
        const int want = targetHeight(e);
        if (e.applySetting && busy < 2 && (!heardFirst || &e == heard)) {
            const bool sameDecoder = e.options.hwDecode == (m_decoder == Decoder::Gpu);
            if (e.queued || e.offline || e.retryPending || (sameDecoder && (e.singleQuality || want == have))) {
                e.applySetting = false;   // o proximo inicio ja usa a opcao nova, ou nada mudaria
            } else if (!e.opening && !e.player->busy()) {
                start(e);
                e.switching = true;
                m_lastReopen = now;
                ++busy;
                allowed = false;
                continue;
            }
        }
        if (e.netChanged && allowed) {
            start(e);
            m_lastReopen = now;
            allowed = false;
            continue;
        }
        if (want == have || e.playingSince == TimePoint{} || !e.player->hasVideo() ||
            e.singleQuality || !isAdaptive(e.channel.url)) {
            e.wantHeight = -1;
            continue;
        }
        if (e.wantHeight != want) { e.wantHeight = want; e.wantSince = now; }

        std::chrono::milliseconds wait;
        if (want == 0 || (have != 0 && want > have)) wait = std::chrono::milliseconds(1500);
        else if (m_layout == Layout::Tabs)           wait = std::chrono::seconds(20);
        else if (e.raisedByTabs)                     wait = std::chrono::seconds(5);
        else                                         wait = std::chrono::seconds(8);

        if (!allowed || now - e.wantSince < wait) continue;
        e.player->log("MultiPlayer: " + e.channel.name + ": qualidade " + std::to_string(have) +
                      " -> " + std::to_string(want));
        start(e);
        m_lastReopen = now;
        allowed = false;
    }
}

void MultiPlayer::tick() {
    reapClosed();
    layoutCells();
    const auto now = Clock::now();

    for (auto& up : m_players) {
        updateHealth(*up, now);
        updateNetwork(*up, now);
    }
    startQueued();
    updateQuality(now);

    if (const Entry* heard = m_audioTap ? find(m_selected) : nullptr)
        AudioTap::instance().listen(heard->player->tapKey());

    for (auto& up : m_players) {
        Entry& e = *up;
        const bool isSelected = e.channel.id == m_selected;
        const bool inView     = m_layout == Layout::Grid || isSelected;

        e.player->setAudioEnabled(isSelected && !m_muted);   // so o selecionado tem som
        e.player->setVideoEnabled(inView);

        // Sem video (radio, conectando, erro) a janela some e a UI desenha a celula.
        e.player->setBounds(e.x, e.y, e.w, e.h);
        e.player->setVisible(m_visible && inView && e.player->hasVideo());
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
        s.state      = e.offline ? VlcPlayer::State::Error : e.player->state();
        s.hasVideo   = e.player->hasVideo();
        s.playing    = e.player->playing();
        s.maxHeight   = e.options.maxHeight;
        s.gpu         = e.player->gpuDecoding();
        s.selected   = (e.channel.id == m_selected);
        s.reconnects = e.offline || s.state == VlcPlayer::State::Playing ? 0 : e.failures;
        s.queued     = e.queued;
        s.offline    = e.offline;
        s.videoHeight = e.player->videoHeight();
        s.error      = e.error;
        s.x = e.x; s.y = e.y; s.width = e.w; s.height = e.h;
        out.push_back(std::move(s));
    }
    return out;
}

} // namespace dfiptv::player
