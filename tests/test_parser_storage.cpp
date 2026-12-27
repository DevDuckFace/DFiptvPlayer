// Teste da camada parser/storage. Compilado por build.bat (ou tests/run_tests.bat).
#include "parser/M3uParser.h"
#include "storage/Storage.h"

#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using namespace dfiptv;
using models::ChannelType;

static int g_fail = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ++g_fail;                                                            \
            std::cerr << "FALHA " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
        }                                                                        \
    } while (0)

static void testSampleParse() {
    const fs::path sample = fs::path(__FILE__).parent_path() / "sample.m3u";
    auto r = parser::loadPlaylist(sample.string(), "pl1");
    CHECK(r.ok);
    CHECK(r.channels.size() == 6);
    if (r.channels.size() < 6) return;

    const auto& globo = r.channels[0];
    CHECK(globo.name == "Globo HD");
    CHECK(globo.tvgId == "globo.br");
    CHECK(globo.logo == "http://logos/globo.png");
    CHECK(globo.group == "Abertos");
    CHECK(globo.type == ChannelType::Tv);
    CHECK(globo.playlistId == "pl1");

    const auto& sbt = r.channels[1];
    CHECK(sbt.name == "SBT, o canal");        // vírgula após o nome é preservada
    CHECK(sbt.userAgent == "VLCTest/1.0");
    CHECK(sbt.referrer == "https://example.com/");

    CHECK(r.channels[2].userAgent.empty());   // EXTVLCOPT não vaza para o canal seguinte
    CHECK(r.channels[2].referrer.empty());

    CHECK(r.channels[2].type == ChannelType::Radio); // radio="true" + grupo "Rádio"/radio
    CHECK(r.channels[3].type == ChannelType::Radio); // .aac
    CHECK(r.channels[3].group == "Música");
    CHECK(r.channels[4].group == "Filmes");          // #EXTGRP como fallback
    CHECK(r.channels[4].name == "Filme X");          // tvg-name como fallback do nome
    CHECK(r.channels[4].type == ChannelType::Tv);
    CHECK(r.channels[5].url == "udp://@239.1.1.1:1234");
    CHECK(r.channels[5].group == "Notícias");
}

static void testRealSample() {
    const fs::path real = fs::path(__FILE__).parent_path() / "real.m3u";
    auto r = parser::loadPlaylist(real.string(), "real");
    CHECK(r.ok);
    CHECK(r.channels.size() == 3);
    if (r.channels.size() < 3) return;
    CHECK(r.channels[0].type == ChannelType::Tv);     // HLS da Mux, grupo TV
    CHECK(r.channels[0].url.find(".m3u8") != std::string::npos);
    CHECK(r.channels[1].type == ChannelType::Radio);  // SomaFM MP3 (grupo Rádio)
    CHECK(r.channels[2].type == ChannelType::Radio);  // SomaFM AAC (grupo Rádio)
}

static void testBomCrlfAndIds() {
    const std::string text = "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:-1,Canal A\r\nhttp://x/a.m3u8\r\n";
    auto r1 = parser::parseM3u(text, "p");
    CHECK(r1.ok && r1.channels.size() == 1);
    if (!r1.channels.empty()) {
        CHECK(r1.channels[0].name == "Canal A");
        CHECK(r1.channels[0].url == "http://x/a.m3u8");
        auto r2 = parser::parseM3u(text, "p");
        CHECK(r2.channels[0].id == r1.channels[0].id);            // estável
        auto r3 = parser::parseM3u(text, "outra");
        CHECK(r3.channels[0].id != r1.channels[0].id);            // depende da playlist
        CHECK(r1.channels[0].id.size() == 16);
    }
}

static void testHlsAndBareUrl() {
    // HLS direto, sem #EXTINF: um único canal com nome = URL.
    auto hls = parser::parseM3u("https://cdn.example.com/live/index.m3u8\n", "p");
    CHECK(hls.ok && hls.channels.size() == 1);
    if (!hls.channels.empty()) CHECK(hls.channels[0].name == hls.channels[0].url);

    // URL solta de arquivo de vídeo.
    auto ts = parser::parseM3u("http://example.com/video.ts\n", "p");
    CHECK(ts.ok && ts.channels.size() == 1);

    // Conteúdo sem nenhuma URL reconhecível => erro.
    auto bad = parser::parseM3u("<html>erro</html>\n", "p");
    CHECK(!bad.ok);
    auto empty = parser::parseM3u("#EXTM3U\n", "p");
    CHECK(!empty.ok);
}

static void testStorage() {
    const fs::path dir = fs::temp_directory_path() / "dfiptv_test_store";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    const fs::path sample = fs::path(__FILE__).parent_path() / "sample.m3u";
    auto parsed = parser::loadPlaylist(sample.string(), "tmp");
    CHECK(parsed.ok);

    std::string pid;
    {
        storage::PlaylistStore ps((dir / "data").string());
        CHECK(ps.load());
        CHECK(ps.all().empty());

        models::Playlist p;
        p.name = "Amostra";
        p.source = sample.string();
        p.type = ChannelType::Tv;
        p.channels = parsed.channels;
        pid = ps.add(p);
        CHECK(!pid.empty());
        CHECK(ps.find(pid) != nullptr);

        CHECK(ps.rename(pid, "Amostra 2"));
        models::Playlist q;
        q.name = "Radios";
        q.source = "x.m3u";
        q.type = ChannelType::Radio;
        ps.add(q);
        CHECK(ps.all().size() == 2);
    }
    {
        // Reabre: metadados e cache dos canais voltam.
        storage::PlaylistStore ps((dir / "data").string());
        CHECK(ps.load());
        CHECK(ps.all().size() == 2);
        auto* p = ps.find(pid);
        CHECK(p != nullptr);
        if (p) {
            CHECK(p->name == "Amostra 2");
            CHECK(p->channels.size() == parsed.channels.size());
            CHECK(!p->channels.empty() && p->channels[0].name == "Globo HD");
        }
        CHECK(ps.reload(pid));                       // reparseia a origem
        CHECK(!ps.reload("nao-existe"));

        // saveChannels: troca os canais em memória e grava o cache.
        std::vector<models::Channel> one{parsed.channels[0]};
        CHECK(ps.saveChannels(pid, one));
        CHECK(ps.find(pid) && ps.find(pid)->channels.size() == 1);
        CHECK(!ps.saveChannels("nao-existe", one));
        {
            storage::PlaylistStore ps2((dir / "data").string());
            ps2.load();
            CHECK(ps2.find(pid) && ps2.find(pid)->channels.size() == 1); // persistido
        }

        CHECK(ps.remove(pid));
        CHECK(ps.find(pid) == nullptr);
        CHECK(!ps.remove(pid));
    }
    {
        storage::PlaylistStore ps((dir / "data").string());
        ps.load();
        CHECK(ps.all().size() == 1);
        CHECK(ps.all()[0].type == ChannelType::Radio);
    }

    {
        storage::FavoritesStore favs((dir / "data").string());
        CHECK(favs.load());
        const auto& ch = parsed.channels[1];
        CHECK(favs.toggle(ch));                      // agora favorito
        CHECK(favs.isFavorite(ch.id));
        {
            storage::FavoritesStore again((dir / "data").string());
            again.load();
            CHECK(again.isFavorite(ch.id));
            const storage::Favorite* f = again.find(ch.id);
            CHECK(f != nullptr);
            if (f) {
                CHECK(f->channel.name == "SBT, o canal");   // snapshot preservado
                CHECK(f->channel.userAgent == "VLCTest/1.0");
            }
        }
        CHECK(!favs.toggle(ch));                     // desfavorita
        CHECK(!favs.isFavorite(ch.id));
        favs.toggle(parsed.channels[0]);
        CHECK(favs.all().size() == 1);
    }

    // JSON corrompido: não quebra, vira .bad e começa vazio.
    {
        std::ofstream f(dir / "data" / "playlists.json", std::ios::binary);
        f << "{ isto não é json";
    }
    {
        storage::PlaylistStore ps((dir / "data").string());
        CHECK(ps.load());
        CHECK(ps.all().empty());
        CHECK(fs::exists(dir / "data" / "playlists.json.bad"));
    }

    fs::remove_all(dir, ec);
}

static void testHidden() {
    const fs::path dir = fs::temp_directory_path() / "dfiptv_test_hidden";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const std::string src = (fs::path(__FILE__).parent_path() / "sample.m3u").string();
    storage::PlaylistStore ps(dir.string());
    models::Playlist p;
    p.name = "A";
    p.source = src;
    const std::string pid = ps.add(p);
    CHECK(ps.reload(pid));
    CHECK(ps.find(pid)->channels.size() == 6);
    CHECK(ps.hiddenCount(pid) == 0 && ps.lastChecked(pid) == 0);
    const auto gone = ps.find(pid)->channels[0];
    storage::FavoritesStore favs(dir.string());
    favs.toggle(gone);

    CHECK(ps.hideChannels(pid, {gone.id, ps.find(pid)->channels[1].id}));
    CHECK(ps.setLastChecked(pid, 123));
    CHECK(ps.find(pid)->channels.size() == 4 && ps.hiddenCount(pid) == 2);
    CHECK(ps.reload(pid) && ps.find(pid)->channels.size() == 4);              // baixar de novo não traz de volta
    CHECK(ps.saveChannels(pid, parser::loadPlaylist(src, pid).channels) && ps.find(pid)->channels.size() == 4);
    storage::PlaylistStore again(dir.string());
    again.load();
    CHECK(again.find(pid)->channels.size() == 4 && again.lastChecked(pid) == 123); // persiste
    CHECK(favs.isFavorite(gone.id));

    CHECK(again.restoreHidden(pid));                                          // volta sem baixar
    CHECK(again.find(pid)->channels.size() == 6 && again.hiddenCount(pid) == 0);
    CHECK(!ps.hideChannels("nao-existe", {"x"}));
    again.hideChannels(pid, {gone.id});
    CHECK(again.remove(pid) && !fs::exists(dir / "hidden" / (pid + ".json")));

    models::Playlist latin;                                                   // nome em Latin-1 não derruba o app
    latin.name = "R\xE1" "dio";
    CHECK(!again.add(latin).empty());
    fs::remove_all(dir, ec);
}

static void testEncodings() {
    struct Case { const char* file; std::vector<std::string> groups, names; };
    const Case cases[] = {
        {"gbk", {"中央新闻", "地方频道", "地方频道"}, {"央视综合", "湖南卫视", "北京卫视高清"}},
        {"gb18030", {"新闻", "新闻"}, {"凤凰卫视中文台", "香港㐂電視"}},
        {"big5", {"新聞", "綜合", "綜合"}, {"民視新聞台", "台灣電視公司", "三立都會台"}},
        {"shiftjis", {"ニュース", "総合", "アニメ"}, {"テレビ東京", "日本テレビ放送網", "表示チャンネル"}},
        {"windows1251", {"Новости", "Кино", "Детские"}, {"Россия 24", "Первый канал", "Карусель"}},
        {"windows1252", {"Notícias", "Español", "Français"}, {"Televisão São Paulo", "Canal Niños", "Télé Québec"}},
        {"windows1254", {"Haber", "Çocuk"}, {"TRT Türk", "Işıklı Şehir Kanalı"}},
        {"utf16le", {"新闻", "Новости", "Notícias"}, {"央视综合", "Россия", "São Paulo"}},
        {"utf16be", {"新闻", "Notícias"}, {"央视综合", "São Paulo"}},
        {"utf8", {"新闻", "Новости", "Notícias"}, {"央视综合", "Россия", "São Paulo"}},
    };
    for (const auto& c : cases) {
        auto r = parser::loadPlaylist((fs::path(__FILE__).parent_path() / "encodings" / (std::string(c.file) + ".m3u")).string(), "pl");
        CHECK(r.ok && r.channels.size() == c.names.size());
        for (size_t i = 0; i < r.channels.size() && i < c.names.size(); ++i) {
            if (r.channels[i].name != c.names[i] || r.channels[i].group != c.groups[i]) {
                ++g_fail;
                std::cerr << "FALHA codificacao " << c.file << " canal " << i << "\n";
            }
        }
        // Valor fixo: se mudar, favoritos e escondidos de quem ja usa o app se perdem.
        CHECK(r.ok && r.channels[0].id == "fde3ffb10b65434f");
    }
    const std::string gbk = "\xC6\xB5" "\xB5\xC0"; // duas letras em GBK
    // Id calculado sobre os bytes originais; a URL segue para o servidor em %XX.
    auto r = parser::parseM3u("#EXTINF:-1,x\nhttp://h/" + gbk + ".m3u8\n", "pl");
    CHECK(r.ok && r.channels[0].id == "bc23b48019eaf377");
    CHECK(r.ok && r.channels[0].url == "http://h/%C6%B5%B5%C0.m3u8");
    // UTF-8 valido nao muda, nem com o servidor dizendo outra coisa.
    r = parser::parseM3u("#EXTINF:-1,央视 ção Россия\nhttp://h/é.ts\n", "pl", "gbk");
    CHECK(r.ok && r.channels[0].name == "央视 ção Россия" && r.channels[0].url == "http://h/é.ts");
    // Lista UTF-8 com uma linha em outra codificacao: so ela e convertida.
    r = parser::parseM3u("#EXTINF:-1,央视\nhttp://h/1\n#EXTINF:-1,Россия\nhttp://h/2\n#EXTINF:-1,Televis\xE3o\nhttp://h/3\n", "pl");
    CHECK(r.ok && r.channels[0].name == "央视" && r.channels[1].name == "Россия" && r.channels[2].name == "Televisão");
    // O servidor decide quando o conteudo sozinho nao basta (coreano parece GBK).
    r = parser::parseM3u("#EXTINF:-1,\xC7\xD1\xB1\xB9\nhttp://h/1\n", "pl", "euc-kr");
    CHECK(r.ok && r.channels[0].name == "한국");
}

int main() {
    testSampleParse();
    testRealSample();
    testBomCrlfAndIds();
    testHlsAndBareUrl();
    testStorage();
    testHidden();
    testEncodings();
    if (g_fail == 0) std::cout << "OK: todos os testes passaram\n";
    else std::cout << g_fail << " falha(s)\n";
    return g_fail == 0 ? 0 : 1;
}
