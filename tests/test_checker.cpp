// Teste do ChannelChecker contra um servidor HTTP falso, dentro do processo.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "checker/ChannelChecker.h"
#include "core/Http.h"
#include "parser/M3uParser.h"
#include "storage/Storage.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>

using namespace dfiptv;
using checker::Health;
using Clock = std::chrono::steady_clock;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { ++g_fail; std::cerr << "FALHA linha " << __LINE__ << ": " #c "\n"; } } while (0)

static std::atomic<int> g_active{0}, g_maxActive{0}, g_flaky{0};
static int g_port = 0;
static std::atomic<int> g_listMode{0}; // o que /lista devolve: 0 lista, 1 página, 2 erro 503

static const char* kPage =
    "\n\n<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n"
    "<link rel=\"dns-prefetch\" href=\"https://github.githubassets.com\">\n"
    "https://solto.example/x\n</head></html>\n";

static bool sendAll(SOCKET s, const std::string& d) {
    size_t off = 0;
    while (off < d.size()) {
        int n = send(s, d.data() + off, (int)(d.size() - off), 0);
        if (n <= 0) return false;
        off += n;
    }
    return true;
}
static void reply(SOCKET s, const std::string& status, const std::string& body, const std::string& extra = "") {
    sendAll(s, "HTTP/1.1 " + status + "\r\nConnection: close\r\nContent-Length: " +
                   std::to_string(body.size()) + "\r\n" + extra + "\r\n" + body);
}
static void serve(SOCKET s) {
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos) {
        int n = recv(s, buf, sizeof buf, 0);
        if (n <= 0) { closesocket(s); return; }
        req.append(buf, n);
    }
    const std::string path = req.substr(4, req.find(' ', 4) - 4);
    std::string ts(1880, '\xFF');             // pacotes TS: sincronismo 0x47 a cada 188 bytes
    for (size_t i = 0; i < ts.size(); i += 188) ts[i] = '\x47';
    auto is = [&](const char* p) { return path == p; };
    if (is("/ok/master.m3u8")) reply(s, "200 OK", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv/media.m3u8\n");
    else if (is("/ok/v/media.m3u8")) reply(s, "200 OK", "#EXTM3U\n#EXT-X-TARGETDURATION:5\n#EXTINF:5,\nold.ts\n#EXTINF:5,\nseg.ts\n");
    else if (is("/ok/v/seg.ts")) reply(s, "200 OK", ts);
    else if (is("/redir.m3u8")) reply(s, "302 Found", "", "Location: /ok/v/media.m3u8\r\n");
    else if (is("/var2.m3u8")) reply(s, "200 OK", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nmorta.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=2\n/ok/v/media.m3u8\n");
    else if (is("/a/b/dots.m3u8")) reply(s, "200 OK", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\n../../ok/v/media.m3u8#cell=x\n");
    else if (is("/lento.m3u8")) reply(s, "200 OK", "#EXTM3U\n#EXTINF:5,\nhang.ts\n");
    else if (is("/pagina")) reply(s, "200 OK", kPage);
    else if (is("/lista")) {
        if (g_listMode == 0) reply(s, "200 OK", "#EXTM3U\n#EXTINF:-1,Um\nhttp://h/1.ts\n#EXTINF:-1,Dois\nhttp://h/2.ts\n#EXTINF:-1,Tres\nhttp://h/3.ts\n");
        else if (g_listMode == 1) reply(s, "200 OK", kPage);
        else reply(s, "503 Fora", "");
    }
    else if (is("/cortada")) sendAll(s, "HTTP/1.1 200 OK\r\nContent-Length: 9000\r\n\r\n#EXTM3U\n#EXTINF:-1,Um\nhttp://h/1.ts\n");
    else if (is("/semext")) reply(s, "200 OK", ts);
    else if (is("/seg404.m3u8")) reply(s, "200 OK", "#EXTM3U\n#EXTINF:5,\nnope1.ts\n#EXTINF:5,\nnope2.ts\n");
    else if (is("/403")) reply(s, "403 Forbidden", "");
    else if (is("/403.ts")) reply(s, "403 Forbidden", "no");
    else if (is("/html.ts")) reply(s, "200 OK", "<!DOCTYPE html><html><body>oi</body></html>", "Content-Type: text/html\r\n");
    else if (is("/mislabeled.ts")) reply(s, "200 OK", ts, "Content-Type: text/html\r\n");
    else if (is("/dash.mpd")) reply(s, "200 OK", "<?xml version=\"1.0\"?><MPD></MPD>");
    else if (is("/json.ts")) reply(s, "200 OK", "{\"error\":\"offline\"}");
    else if (is("/icy")) sendAll(s, "ICY 200 OK\r\nicy-name: x\r\n\r\n" + ts);
    else if (is("/flaky.ts")) { if (g_flaky++ == 0) reply(s, "500 Erro", ""); else reply(s, "200 OK", ts); }
    else if (is("/ua.ts")) {
        const bool good = req.find("User-Agent: MeuUA/1") != std::string::npos && req.find("Referer: http://ref/") != std::string::npos;
        reply(s, good ? "200 OK" : "400 Bad", ts);
    } else if (is("/infinite.ts")) {
        sendAll(s, "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");
        for (int i = 0; i < 100000 && sendAll(s, ts); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } else if (path.rfind("/hang", 0) == 0) std::this_thread::sleep_for(std::chrono::seconds(20));
    else if (path.rfind("/slow", 0) == 0) {
        int now = ++g_active, m = g_maxActive;
        while (now > m && !g_maxActive.compare_exchange_weak(m, now)) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        --g_active;
        reply(s, "200 OK", ts);
    } else reply(s, "404 Not Found", "");
    shutdown(s, SD_SEND);
    closesocket(s);
}

static std::string base() { return "http://127.0.0.1:" + std::to_string(g_port); }
static models::Channel ch(const std::string& id, const std::string& url) {
    models::Channel c; c.id = id; c.name = id; c.url = url; return c;
}
static checker::Progress waitEnd(checker::ChannelChecker& c, int maxSec = 40) {
    const auto end = Clock::now() + std::chrono::seconds(maxSec);
    while (!c.progress().finished && Clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return c.progress();
}

static void testSources() {
    using parser::loadPlaylist;
    using parser::normalizeSource;
    // 1. página da web não é lista
    auto r = loadPlaylist(base() + "/pagina", "p");
    CHECK(!r.ok && r.channels.empty());
    CHECK(r.errorKey == "playlist.error.html_page");
    // linhas soltas: só o que começa como endereço vira canal; lista sem #EXTM3U continua valendo
    r = parser::parseM3u("veja em https://site.com\n\"url\": \"https://a/b\"\n// nota http://x\nhttp://h/a\nrtsp://h/b\nC:\\v\\c.mp4\nfilme.mkv\n", "p");
    CHECK(r.ok && r.channels.size() == 4);
    // links do GitHub
    const std::string raw = "https://raw.githubusercontent.com/u/r/main/pasta/l.m3u";
    CHECK(normalizeSource(" https://github.com/u/r/blob/main/pasta/l.m3u ") == raw);
    CHECK(normalizeSource("https://github.com/u/r/raw/main/pasta/l.m3u?raw=true#L3") == raw);
    CHECK(normalizeSource("https://github.com/u/r") == "https://github.com/u/r");
    CHECK(normalizeSource(raw) == raw);
    // origem que já é o stream => um canal
    for (const std::string& u : {base() + "/ok/master.m3u8", base() + "/ok/v/media.m3u8", base() + "/infinite.ts",
                                 base() + "/semext", std::string("rtsp://h/x")}) {
        r = loadPlaylist(u, "p");
        if (!(r.ok && r.channels.size() == 1 && r.channels[0].url == u)) { ++g_fail; std::cerr << "FALHA stream direto " << u << "\n"; }
    }

    // 2. mensagens simples
    const std::pair<std::string, const char*> errs[] = {
        {base() + "/nada", "not_found"}, {base() + "/403", "forbidden"}, {base() + "/cortada", "interrupted"},
        {"http://127.0.0.1:1/l.m3u", "connect"}, {"http://nao-existe.invalid/l.m3u", "no_host"}};
    for (auto& [u, part] : errs) {
        r = loadPlaylist(u, "p");
        if (r.ok || r.errorKey != std::string("playlist.error.") + part || r.error.find("win32") != std::string::npos || r.error.find("WinHttp") != std::string::npos) {
            ++g_fail; std::cerr << "FALHA erro " << u << ": " << r.error << "\n";
        }
    }

    // 1 e 3. storage: lixo antigo, falha de rede, conjunto de escondidos
    const auto dir = std::filesystem::temp_directory_path() / "dfiptv_test_sources";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    storage::PlaylistStore ps(dir.string());
    models::Playlist p; p.name = "L"; p.source = base() + "/lista"; p.isUrl = true;
    const std::string id = ps.add(p);
    CHECK(ps.reload(id) && ps.find(id)->channels.size() == 3);
    for (int mode : {1, 2}) { // página temporária ou servidor fora: mantém a lista boa
        g_listMode = mode;
        std::string err;
        CHECK(!ps.reload(id, &err) && !err.empty() && ps.find(id)->channels.size() == 3);
    }
    const auto all = ps.allChannels(id);
    CHECK(all.size() == 3 && ps.hiddenIds(id).empty());
    CHECK(ps.setHidden(id, {all[0].id, all[1].id, "sumiu"}));
    CHECK(ps.find(id)->channels.size() == 1 && ps.allChannels(id).size() == 3 && ps.hiddenCount(id) == 2);
    auto h = ps.hiddenIds(id);
    h.erase(all[0].id);      // voltou ao ar
    h.insert(all[2].id);     // caiu
    CHECK(ps.setLastChecked(id, 9) && ps.setHidden(id, h) && ps.lastChecked(id) == 9);
    CHECK(ps.find(id)->channels.size() == 1 && ps.find(id)->channels[0].id == all[0].id);
    storage::PlaylistStore again(dir.string());
    again.load();
    CHECK(again.find(id)->channels.size() == 1 && again.hiddenIds(id) == h);
    CHECK(!ps.setHidden("nao-existe", {}));

    auto junk = [](const std::string& url) { auto c = ch(url, url); return c; };
    models::Playlist bad; bad.name = "Pagina"; bad.source = base() + "/pagina";
    bad.channels = {junk("<link rel=\"x\" href=\"https://github.githubassets.com\">"), junk("https://solto.example/x")};
    const std::string badId = ps.add(bad);
    auto mixed = bad; mixed.channels.push_back(ch("Bom", "http://h/bom.ts"));
    const std::string mixId = ps.add(mixed);
    storage::PlaylistStore reopened(dir.string());
    reopened.load();         // ao abrir o app, o lixo antigo some; canal de verdade fica
    CHECK(reopened.find(badId)->channels.empty());
    CHECK(reopened.find(mixId)->channels.size() == 1);
    std::filesystem::remove_all(dir, ec);
}

int main() {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ls, (sockaddr*)&a, sizeof a); listen(ls, 200);
    int len = sizeof a; getsockname(ls, (sockaddr*)&a, &len); g_port = ntohs(a.sin_port);
    std::thread([ls] { for (;;) { SOCKET s = accept(ls, 0, 0); if (s != INVALID_SOCKET) std::thread(serve, s).detach(); } }).detach();

    testSources();

    checker::Options opt;
    opt.firstTimeoutMs = 700; opt.retryTimeoutMs = 1500;
    opt.controlUrls = {base() + "/ok/v/seg.ts"};

    { // cada tipo de resposta
        checker::ChannelChecker c(opt);
        auto ua = ch("ua", base() + "/ua.ts"); ua.userAgent = "MeuUA/1"; ua.referrer = "http://ref/";
        c.start({ch("hls", base() + "/ok/master.m3u8"), ch("redir", base() + "/redir.m3u8"), ch("var2", base() + "/var2.m3u8"),
                 ch("seg404", base() + "/seg404.m3u8"), ch("403", base() + "/403.ts"), ch("html", base() + "/html.ts"),
                 ch("mis", base() + "/mislabeled.ts"), ch("dash", base() + "/dash.mpd"), ch("json", base() + "/json.ts"),
                 ch("icy", base() + "/icy"),
                 ch("dots", base() + "/a/b/dots.m3u8"), ch("lento", base() + "/lento.m3u8"), ch("flaky", base() + "/flaky.ts"), ua, ch("inf", base() + "/infinite.ts"),
                 ch("hang", base() + "/hang"), ch("refused", "http://127.0.0.1:1/x.ts"), ch("udp", "udp://@239.1.1.1:1"),
                 ch("udp", "udp://@239.1.1.1:1")});
        auto p = waitEnd(c);
        auto r = c.results();
        std::map<std::string, Health> want{{"hls", Health::Online}, {"redir", Health::Online}, {"var2", Health::Online},
            {"seg404", Health::Offline}, {"403", Health::Offline}, {"html", Health::Offline}, {"mis", Health::Online},
            {"dash", Health::Online}, {"json", Health::Offline}, {"icy", Health::Unknown}, {"flaky", Health::Online},
            {"ua", Health::Online}, {"inf", Health::Online}, {"hang", Health::Offline}, {"refused", Health::Offline}, {"udp", Health::Unknown},
            {"dots", Health::Online}, {"lento", Health::Unknown}};
        for (auto& [id, h] : want)
            if (r[id].health != h) { ++g_fail; std::cerr << "FALHA canal " << id << ": " << r[id].reason << "\n"; }
        CHECK(p.finished && !p.running && !p.cancelled && p.abortReason.empty());
        CHECK(p.total == 18 && p.done == 18);
        CHECK(r["403"].reason.find("bloqueio regional") != std::string::npos);
        c.start({ch("hls", base() + "/ok/master.m3u8")}); // segunda checagem no mesmo objeto
        p = waitEnd(c);
        CHECK(p.total == 1 && p.online == 1);
    }
    { // limite por host
        checker::ChannelChecker c(opt);
        std::vector<models::Channel> v;
        for (int i = 0; i < 40; ++i) v.push_back(ch(std::to_string(i), base() + "/slow" + std::to_string(i)));
        c.start(v);
        auto p = waitEnd(c);
        CHECK(p.online == 40);
        CHECK(g_maxActive == 4);
    }
    for (int n : {3, 60}) { // sem rede: aborta e nada fica Offline (lista curta e longa)
        auto o = opt; o.controlUrls = {"http://127.0.0.1:1/a", "http://127.0.0.1:1/b"};
        checker::ChannelChecker c(o);
        std::vector<models::Channel> v;
        for (int i = 0; i < n; ++i) v.push_back(ch(std::to_string(i), "http://127.0.0." + std::to_string(2 + i) + ":1/x.ts"));
        c.start(v);
        auto p = waitEnd(c);
        CHECK(p.finished && p.abortKey == "check.abort.no_internet" && p.offline == 0);
    }
    { // 60 recusas seguidas (ex.: antivírus) com internet ok: Offline, sem abortar, e o canal bom passa
        checker::ChannelChecker c(opt);
        std::vector<models::Channel> v;
        for (int i = 0; i < 60; ++i) v.push_back(ch(std::to_string(i), "http://127.0.0." + std::to_string(2 + i) + ":1/x.ts"));
        v.push_back(ch("bom", base() + "/ok/v/seg.ts"));
        c.start(v);
        auto p = waitEnd(c);
        CHECK(p.finished && p.abortReason.empty() && p.offline == 60 && p.online == 1);
        auto r = c.results();
        CHECK(r["0"].reason.find("bloqueado ou recusado") != std::string::npos ||
              r["0"].reason.find("tempo esgotado") != std::string::npos);
        std::cout << "motivo da recusa: " << r["0"].reason << "\n";
    }
    { // cancelar e destruir com requisições presas
        auto t0 = Clock::now();
        {
            auto o = opt; o.firstTimeoutMs = 10000;
            checker::ChannelChecker c(o);
            std::vector<models::Channel> v;
            for (int i = 0; i < 20; ++i) v.push_back(ch(std::to_string(i), base() + "/hang" + std::to_string(i)));
            c.start(v);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            t0 = Clock::now();
            c.cancel();
            auto p = c.progress();
            CHECK(p.cancelled && p.finished && !p.running && p.offline == 0);
        }
        CHECK(Clock::now() - t0 < std::chrono::seconds(2));
    }
    CHECK(http::resolveRelative("https://h/a/b.m3u8?x=1", "//cdn/z.ts") == "https://cdn/z.ts");
    CHECK(http::resolveRelative("https://h/a/b.m3u8?x=1", "?t=2") == "https://h/a/b.m3u8?t=2");

    std::cout << (g_fail ? "FALHOU: checker\n" : "OK: checker\n") << std::flush;
    std::_Exit(g_fail ? 1 : 0);
}
