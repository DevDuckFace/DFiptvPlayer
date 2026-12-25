#include "checker/ChannelChecker.h"
#include "core/Http.h"
#include "core/Messages.h"
#include "core/Util.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>

namespace dfiptv::checker {

using Clock = std::chrono::steady_clock;

// Resultado de testar um canal (uma tentativa).
struct Outcome {
    Health      health = Health::Unknown;
    std::string reason;
    bool        gotResponse = false; // houve resposta HTTP (rede está ok)
    bool        cancelled = false;   // parado por cancelamento: não conta
};

struct Job {
    models::Channel ch;
    std::string     host;
    int             attempt = 1;
};

struct Budget {
    Clock::time_point end;
    int left() const {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
        return static_cast<int>(std::max<long long>(0, ms));
    }
};

struct ChannelChecker::State {
    Options opt;
    mutable std::mutex mtx;
    std::condition_variable cv;
    std::deque<Job> queue;
    // Jobs cujo host está no limite; voltam à fila quando abre vaga nele.
    std::unordered_map<std::string, std::deque<Job>> waiting;
    int  waitingCount = 0;
    bool pendingEmpty() const { return queue.empty() && waitingCount == 0 && inFlight == 0; }
    std::unordered_map<std::string, int> hostActive;
    int  inFlight = 0;
    bool netCheckRunning = false;
    int  failStreak = 0;                  // tentativas seguidas sem nenhuma resposta HTTP
    std::vector<std::string> recentFail;  // Offline decididos sem resposta na sequência atual
    std::unordered_map<std::string, Result> results;
    Progress prog;
    std::atomic<bool> stop{false};        // cancelamento (usuário ou aborto por rede)
    bool userCancel = false;
};

namespace {

Outcome fail(std::string reason, bool gotResponse) {
    Outcome o;
    o.health = Health::Offline;
    o.reason = std::move(reason);
    o.gotResponse = gotResponse;
    return o;
}

Outcome ok(std::string reason) {
    Outcome o;
    o.health = Health::Online;
    o.reason = std::move(reason);
    o.gotResponse = true;
    return o;
}

Outcome cancelledOutcome() {
    Outcome o;
    o.cancelled = true;
    return o;
}

bool isRealtimeProtocol(const std::string& lowerUrl) {
    return util::startsWith(lowerUrl, "rtsp://") || util::startsWith(lowerUrl, "rtp://") ||
           util::startsWith(lowerUrl, "udp://") || util::startsWith(lowerUrl, "rtmp://") ||
           util::startsWith(lowerUrl, "rtmps://") || util::startsWith(lowerUrl, "mms://");
}

bool isHttpUrl(const std::string& lowerUrl) {
    return util::startsWith(lowerUrl, "http://") || util::startsWith(lowerUrl, "https://");
}

bool looksManifest(const std::string& lowerUrl) {
    return lowerUrl.find(".m3u") != std::string::npos || lowerUrl.find(".mpd") != std::string::npos;
}

// Só olha o corpo: muitos servidores rotulam mídia como text/html.
bool isHtml(const std::string& body) {
    const std::string head = util::lower(util::trim(body.substr(0, 512)));
    if (head.empty() || head[0] != '<') return false;
    return head.find("<html") != std::string::npos || head.find("<!doctype") != std::string::npos ||
           head.find("<head") != std::string::npos || head.find("<body") != std::string::npos;
}

std::string httpFailureText(const http::Response& r, const char* where) {
    if (r.status == 0 || (r.status >= 200 && r.status < 300)) {
        if (r.error == "timeout" || r.error.find("win32 12002") != std::string::npos) return "tempo esgotado " + std::string(where);
        if (r.error.find("win32 12029") != std::string::npos || r.error.find("win32 12030") != std::string::npos)
            return "bloqueado ou recusado " + std::string(where); // servidor, firewall ou antivírus
        if (r.error.find("win32 12007") != std::string::npos)
            return "endereço não existe (DNS) " + std::string(where);
        return "a conexão falhou " + std::string(where);
    }
    if (r.status == 403 || r.status == 451)
        return "HTTP " + std::to_string(r.status) + " " + where +
               ": acesso negado (possível bloqueio regional)";
    if (r.status == 404 || r.status == 410)
        return "HTTP " + std::to_string(r.status) + " " + where + ": não encontrado";
    return "HTTP " + std::to_string(r.status) + " " + where;
}

// Busca uma URL respeitando o prazo restante do canal, UA/Referer e cancelamento.
http::Response fetch(ChannelChecker::State& s, const models::Channel& ch, const std::string& url,
                     size_t maxBytes, const Budget& budget) {
    http::Response none;
    const int left = budget.left();
    if (left <= 0) {
        none.error = "timeout";
        return none;
    }
    http::Request r;
    r.method = "GET";
    r.url = url;
    r.timeoutMs = left;
    r.totalTimeoutMs = left;
    r.maxBytes = maxBytes;
    r.cancel = &s.stop;
    if (!ch.userAgent.empty()) r.headers["User-Agent"] = ch.userAgent;
    if (!ch.referrer.empty()) r.headers["Referer"] = ch.referrer;
    return http::send(r);
}

bool isTimeout(const http::Response& r) {
    return r.error == "timeout" || r.error.find("win32 12002") != std::string::npos;
}

// Status de erro, ou corpo que não chegou por prazo/queda de conexão.
bool failedStatus(const http::Response& r) {
    return r.status < 200 || r.status >= 300 || (r.body.empty() && !r.error.empty());
}

// Falhas que não provam que o canal morreu (o VLC pode tocar): ficam Unknown.
//  12152 = resposta não-HTTP (ex.: "ICY 200 OK" do Shoutcast); 12175 = certificado.
Outcome requestFailure(const http::Response& r, const char* where, bool deep = false) {
    Outcome o = fail(httpFailureText(r, where), r.status != 0);
    if (r.status == 429) {
        o.health = Health::Unknown;
        o.reason = "HTTP 429: servidor limitou as requisições";
    } else if (deep && isTimeout(r)) {
        // A lista do canal veio válida: está no ar, só que lento demais para concluir.
        o.health = Health::Unknown;
        o.reason = "lento: respondeu, mas não deu tempo de confirmar";
    } else if (r.error.find("win32 12152") != std::string::npos) {
        o.health = Health::Unknown;
        o.gotResponse = true;
        o.reason = "servidor respondeu fora do padrão HTTP (ex.: Shoutcast)";
    } else if (r.error.find("win32 12175") != std::string::npos) {
        o.health = Health::Unknown;
        o.gotResponse = true;
        o.reason = "certificado HTTPS não aceito";
    }
    return o;
}

// Todas as URIs do manifesto, na ordem.
std::vector<std::string> allUris(const std::string& manifest) {
    std::vector<std::string> out;
    for (const auto& raw : util::split(manifest, '\n')) {
        std::string line = util::trim(raw);
        if (!line.empty() && line[0] != '#') out.push_back(std::move(line));
    }
    return out;
}

// Confere um manifesto HLS: segue uma variante e pega um segmento.
Outcome checkHls(ChannelChecker::State& s, const models::Channel& ch, const std::string& manifest,
                 const std::string& baseUrl, const Budget& budget, int depth) {
    const std::vector<std::string> uris = allUris(manifest);
    if (manifest.find("#EXT-X-STREAM-INF") != std::string::npos) {
        if (depth >= 1) return fail("HLS: master aponta para outro master", true);
        if (uris.empty()) return fail("HLS: master sem variantes", true);
        // Uma variante morta não condena o canal: tenta até três.
        Outcome last;
        for (size_t i = 0; i < uris.size() && i < 3; ++i) {
            http::Response r = fetch(s, ch, http::resolveRelative(baseUrl, uris[i]), 2 * 1024 * 1024, budget);
            if (s.stop.load()) return cancelledOutcome();
            if (failedStatus(r)) last = requestFailure(r, "na variante HLS", true);
            else if (r.body.find("#EXTM3U") == std::string::npos && isTimeout(r))
                last = requestFailure(r, "na variante HLS", true);
            else if (r.body.empty()) { // costuma ser passageiro: não condena o canal
                last = fail("HLS: variante veio vazia, não confirmado", true);
                last.health = Health::Unknown;
            } else if (r.body.find("#EXTM3U") == std::string::npos)
                last = fail("HLS: variante não é m3u8 válido", true);
            else last = checkHls(s, ch, r.body, r.finalUrl, budget, depth + 1);
            if (last.cancelled || last.health == Health::Online || budget.left() <= 0) return last;
        }
        return last;
    }

    if (uris.empty()) return fail("HLS: playlist sem segmentos", true);
    // Ao vivo, o segmento mais antigo pode expirar antes de ser pedido: começa pelo
    // mais novo. Gravado (ENDLIST) começa pelo primeiro. Se falhar, tenta outro.
    std::vector<size_t> order;
    if (manifest.find("#EXT-X-ENDLIST") != std::string::npos) order = {0, uris.size() - 1};
    else order = {uris.size() - 1, uris.size() / 2};
    if (order[0] == order[1]) order.pop_back();
    Outcome last;
    for (size_t i : order) {
        http::Response r = fetch(s, ch, http::resolveRelative(baseUrl, uris[i]), 4 * 1024, budget);
        if (s.stop.load()) return cancelledOutcome();
        if (failedStatus(r)) last = requestFailure(r, "no segmento HLS", true);
        else if (r.body.empty()) last = fail("HLS: segmento sem bytes", true);
        else if (isHtml(r.body)) last = fail("HLS: segmento é uma página HTML", true);
        else return ok("HLS: segmento devolveu bytes");
        if (budget.left() <= 0) break;
    }
    return last;
}

// Testa um canal http(s): manifesto (HLS/DASH) ou bytes de mídia reais.
Outcome checkHttp(ChannelChecker::State& s, const Job& job, int timeoutMs) {
    const Budget budget{Clock::now() + std::chrono::milliseconds(timeoutMs)};
    const std::string lower = util::lower(job.ch.url);
    const size_t cap = looksManifest(lower) ? 2 * 1024 * 1024 : 16 * 1024;

    http::Response first = fetch(s, job.ch, job.ch.url, cap, budget);
    if (s.stop.load()) return cancelledOutcome();
    if (failedStatus(first)) return requestFailure(first, "no canal");
    if (first.body.empty()) return fail("sem dados", true);

    const std::string head = first.body.substr(0, 1024);
    if (head.find("#EXTM3U") != std::string::npos)
{
        // Respondeu com lista válida: na 2ª tentativa, dá um prazo novo ao resto.
        const Budget rest = job.attempt == 1 ? budget
                                             : Budget{Clock::now() + std::chrono::milliseconds(timeoutMs)};
        return checkHls(s, job.ch, first.body, first.finalUrl, rest, 0);
    }
    if (first.body.find("<MPD") != std::string::npos) return ok("DASH: manifesto válido");
    if (isHtml(first.body)) return fail("página HTML em vez de mídia (HTTP 200)", true);

    const std::string path = lower.substr(0, lower.find_first_of("?#"));
    if (util::endsWith(path, ".mpd")) return fail("DASH: manifesto inválido", true);
    if (util::endsWith(path, ".m3u8")) {
        // Alguns servidores entregam TS direto numa URL .m3u8, e isso toca.
        if (static_cast<unsigned char>(first.body[0]) == 0x47) return ok("bytes de mídia recebidos");
        return fail("HLS: manifesto inválido", true);
    }
    // Só texto (JSON de erro, .pls...) não é mídia; .pls/.xspf podem tocar no VLC.
    const bool text = std::all_of(head.begin(), head.end(), [](unsigned char c) {
        return c == '\t' || c == '\r' || c == '\n' || (c >= 0x20 && c < 0x7F);
    });
    if (text) {
        Outcome o = fail("texto em vez de mídia (HTTP 200)", true);
        const std::string low = util::lower(head);
        if (low.find("[playlist]") != std::string::npos || low.find("<playlist") != std::string::npos ||
            low.find("://") != std::string::npos) {
            o.health = Health::Unknown;
            o.reason = "lista dentro de lista: não testado";
        }
        return o;
    }
    return ok("bytes de mídia recebidos");
}

// Conta Offline/Online/Unknown mantendo `done` coerente.
void applyResult(ChannelChecker::State& s, const std::string& id, Result r) {
    auto dec = [&](Health h, int delta) {
        if (h == Health::Online) s.prog.online += delta;
        else if (h == Health::Offline) s.prog.offline += delta;
        else s.prog.unknown += delta;
    };
    auto it = s.results.find(id);
    if (it != s.results.end()) {
        dec(it->second.health, -1);
        it->second = r;
    } else {
        s.results.emplace(id, r);
    }
    dec(r.health, +1);
    s.prog.done = s.prog.online + s.prog.offline + s.prog.unknown;
}

bool takeJob(ChannelChecker::State& s, Job& out) {
    while (!s.queue.empty()) {
        Job j = std::move(s.queue.front());
        s.queue.pop_front();
        int& active = s.hostActive[j.host];
        if (active >= s.opt.perHostLimit) {
            std::string host = j.host;
            s.waiting[host].push_back(std::move(j));
            ++s.waitingCount;
            continue;
        }
        ++active;
        ++s.inFlight;
        out = std::move(j);
        return true;
    }
    return false;
}

void releaseHost(ChannelChecker::State& s, const std::string& host) {
    --s.hostActive[host];
    --s.inFlight;
    auto it = s.waiting.find(host);
    if (it == s.waiting.end()) return;
    s.queue.push_front(std::move(it->second.front()));
    it->second.pop_front();
    --s.waitingCount;
    if (it->second.empty()) s.waiting.erase(it);
}

void finish(ChannelChecker::State& s) {
    s.prog.running = false;
    s.prog.finished = true;
    s.prog.cancelled = s.userCancel;
}

// Confirma que a internet está no ar: qualquer controle respondendo basta.
bool runControls(ChannelChecker::State& s) {
    for (const auto& url : s.opt.controlUrls) {
        http::Request r;
        r.method = "GET";
        r.url = url;
        r.timeoutMs = 5000;
        r.totalTimeoutMs = 5000;
        r.maxBytes = 1024;
        r.cancel = &s.stop;
        http::Response resp = http::send(r);
        if (s.stop.load()) return false;
        if (resp.status >= 200 && resp.status < 300) return true;
    }
    return false;
}

// Aborta sem remover nada: canais marcados Offline durante a queda viram Unknown.
void abortOutage(ChannelChecker::State& s) {
    if (s.stop.load()) return;
    s.stop = true;
    s.prog.abortReason = msg::kCheckOffline.pt;
    s.prog.abortKey = msg::kCheckOffline.key;
    for (const auto& id : s.recentFail) {
        auto it = s.results.find(id);
        if (it != s.results.end() && it->second.health == Health::Offline)
            applyResult(s, id, Result{Health::Unknown, "rede caiu durante a checagem"});
    }
    s.recentFail.clear();
    finish(s);
}

// Aplica o resultado de uma tentativa. Chamado com o lock segurando.
void handleOutcome(ChannelChecker::State& s, const Job& job, const Outcome& o, bool& needNetCheck) {
    if (o.gotResponse) {
        s.failStreak = 0;
        s.recentFail.clear();
    }
    if (o.health == Health::Online) {
        applyResult(s, job.ch.id, Result{Health::Online, o.reason});
        return;
    }
    if (job.attempt == 1) {
        // Segunda tentativa no fim da fila, com prazo maior, antes de decidir.
        Job again = job;
        again.attempt = 2;
        s.queue.push_back(std::move(again));
    } else {
        applyResult(s, job.ch.id, Result{o.health, o.reason}); // Offline ou inconclusivo
        if (!o.gotResponse) s.recentFail.push_back(job.ch.id);
    }
    if (!o.gotResponse) {
        ++s.failStreak;
        if (s.failStreak >= s.opt.failStreakToCheckNetwork && !s.netCheckRunning) {
            s.netCheckRunning = true;
            needNetCheck = true;
        }
    }
}

void workerMain(std::shared_ptr<ChannelChecker::State> st) {
    ChannelChecker::State& s = *st;
    std::unique_lock<std::mutex> lk(s.mtx);
    auto checkNetwork = [&] { // com s.netCheckRunning já marcado
        lk.unlock();
        const bool netOk = runControls(s);
        lk.lock();
        s.netCheckRunning = false;
        if (netOk) {
            s.failStreak = 0;
            s.recentFail.clear();
        } else {
            abortOutage(s);
        }
        s.cv.notify_all();
    };

    while (!s.stop.load() && !s.prog.finished) {
        Job job;
        if (!takeJob(s, job)) {
            if (s.pendingEmpty() && !s.netCheckRunning) {
                // Fim da fila. Falhas sem resposta ainda não confirmadas (lista curta,
                // ou rede que caiu no final) exigem um último teste de rede.
                if (s.recentFail.empty()) {
                    finish(s);
                    s.cv.notify_all();
                    break;
                }
                s.netCheckRunning = true;
                checkNetwork();
                continue;
            }
            s.cv.wait(lk);
            continue;
        }

        const int timeout = job.attempt == 1 ? s.opt.firstTimeoutMs : s.opt.retryTimeoutMs;
        lk.unlock();
        Outcome o = checkHttp(s, job, timeout);
        lk.lock();
        releaseHost(s, job.host);
        if (s.stop.load()) break;
        bool needNetCheck = false;
        if (!o.cancelled) handleOutcome(s, job, o, needNetCheck);
        s.cv.notify_all();
        if (needNetCheck) checkNetwork();
    }
}

} // namespace

ChannelChecker::ChannelChecker(Options options) : m_state(std::make_shared<State>()) {
    m_state->opt = std::move(options);
}

ChannelChecker::~ChannelChecker() {
    // Não espera as threads: elas seguram o estado (shared_ptr) e saem sozinhas
    // quando o cancelamento for visto entre as leituras de rede.
    cancel();
}

void ChannelChecker::start(std::vector<models::Channel> channels) {
    if (progress().running) return;
    // Estado novo a cada checagem: threads antigas ainda saindo ficam com o delas.
    auto fresh = std::make_shared<State>();
    fresh->opt = m_state->opt;
    State& s = *fresh;

    std::unordered_set<std::string> seen;
    for (auto& ch : channels) {
        if (!seen.insert(ch.id).second) continue;
        const std::string lower = util::lower(ch.url);
        if (isRealtimeProtocol(lower)) {
            applyResult(s, ch.id, Result{Health::Unknown, "protocolo não testado (rtsp/udp/rtp/rtmp)"});
        } else if (!isHttpUrl(lower)) {
            applyResult(s, ch.id, Result{Health::Unknown, "tipo de endereço não testado"});
        } else {
            http::Url u = http::parseUrl(ch.url);
            if (!u.valid) {
                applyResult(s, ch.id, Result{Health::Unknown, "endereço não reconhecido"});
                continue;
            }
            Job j;
            j.host = util::lower(u.host);
            j.ch = std::move(ch);
            s.queue.push_back(std::move(j));
        }
    }
    s.prog.total = static_cast<int>(seen.size());
    s.prog.running = !s.queue.empty();
    s.prog.finished = s.queue.empty();
    m_state = fresh;
    if (s.prog.finished) return;
    const int workers = std::clamp(s.opt.concurrency, 1, 256);
    for (int i = 0; i < workers; ++i) std::thread(workerMain, fresh).detach();
}

void ChannelChecker::cancel() {
    State& s = *m_state;
    std::lock_guard<std::mutex> lk(s.mtx);
    if (!s.prog.running) return;
    s.userCancel = true;
    s.stop = true;
    finish(s);
    s.cv.notify_all();
}

Progress ChannelChecker::progress() const {
    std::lock_guard<std::mutex> lk(m_state->mtx);
    return m_state->prog;
}

std::unordered_map<std::string, Result> ChannelChecker::results() const {
    std::lock_guard<std::mutex> lk(m_state->mtx);
    return m_state->results;
}

} // namespace dfiptv::checker
