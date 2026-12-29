// Contrato da SubtitleService, conferido na versão de mentira.
#include "FakeSubtitleService.h"
#include "subtitles/Answer.h"
#include "subtitles/CaptureFilter.h"
#include "subtitles/ModelFile.h"
#include "subtitles/SpeechCutter.h"
#include "subtitles/Language.h"
#include "subtitles/Pages.h"
#include "subtitles/PackItems.h"   // os dois cabeçalhos precisam conviver
#include "subtitles/Protocol.h"
#include "subtitles/TinyText.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <set>

using namespace dfiptv::subtitles;
using Svc = SubtitleService::State;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FALHOU linha %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

static int columns(const std::string& s) {   // ideogramas (3 bytes, a partir de U+2E80) contam em dobro
    int n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) n += c >= 0xE3 ? 2 : 1;
    return n;
}

// O texto do TinyASR, que volta atrás nas últimas palavras: o que apareceu só cresce.
static void testTinyText() {
    const auto words = [](std::initializer_list<std::pair<const char*, int>> list) {
        std::vector<Unit> v;
        for (const auto& [t, at] : list) v.push_back({t, true, at, at + 200});
        return v;
    };
    TinyText t;
    CHECK(!t.add({{{}, words({{"On", 2000}, {"Monday", 2200}})}}) && t.units().empty());   // as duas últimas esperam
    CHECK(t.add({{{}, words({{"on", 2000}, {"Monday", 2200}, {"Netanyahu", 2600}, {"accused", 3400}, {"Eisencuts.", 3800}})}}));
    CHECK(textOf(t.units()) == "on Monday Netanyahu" && !t.final());
    // Só o fim da frase, com horas um pouco diferentes: continua de onde parou.
    CHECK(t.add({{{}, words({{"Netanyahu", 2650}, {"accused", 3420}, {"Eisencott's", 3750}, {"cabinet", 4400}, {"of", 4900}})}}));
    CHECK(textOf(t.units()) == "on Monday Netanyahu accused Eisencott's");
    CHECK(t.add({{words({{"On", 2010}, {"Monday", 2200}, {"Netanyahu", 2640}, {"accuses", 3400}, {"Eisencott's", 3760}, {"cabinet.", 4400}}), {}}}));
    CHECK(textOf(t.units()) == "on Monday Netanyahu accused Eisencott's cabinet." && t.final());
    CHECK(!t.add({{{}, {}}}) && t.units().empty() && !t.final());
    CHECK(t.add({{{}, words({{"Recent", 20600}, {"it", 20800}, {"x", 20900}})}}) && textOf(t.units()) == "Recent");
    // Confirmou menos do que já apareceu: a frase ainda não fecha.
    CHECK(t.add({{{}, words({{"Recent", 20600}, {"attacks", 21000}, {"on", 21400}, {"oil", 21600}, {"tankers", 22000}})}}));
    CHECK(!t.add({{words({{"Recent", 20600}, {"attacks", 21000}}), {}}}) && textOf(t.units()) == "Recent attacks on" && !t.final());

    // Com a hora de cada palavra, o cortador não a estima nem perde nada.
    PhraseSplitter s(84);
    const auto p = s.update(words({{"Good", 100}, {"evening.", 400}, {"The", 900}}), false);
    CHECK(p.size() == 2 && p[0].final && textOf(p[0].units) == "Good evening." && p[1].units[0].start == 900);
    const auto q = s.update(words({{"Good", 100}, {"evening.", 400}, {"The", 900}, {"news", 1200}}), true);
    CHECK(q.size() == 1 && q[0].final && textOf(q[0].units) == "The news");
}

static void testTinyLanguage() {
    using G = std::vector<TinyLanguage::Guess>;
    TinyLanguage l;
    CHECK(!l.add(5200, G{{"fr", .9f}}) && l.doubting() && l.language().empty());   // uma só não basta
    CHECK(l.add(6000, G{{"fr", .9f}}) && l.language() == "fr");
    CHECK(!l.add(9000, G{{"pt", .95f}}) && !l.add(9000, G{{"fr", .7f}}) && !l.add(9000, G{{"pt", .95f}}) && l.language() == "fr");
    CHECK(!l.add(1500, G{{"es", .5f}}) && l.doubting());   // pouca fala não desmente
    CHECK(l.add(9000, G{{"pt", .85f}}) && l.language() == "pt");
    CHECK(!l.add(9000, G{{"es", .7f}}) && !l.add(9000, G{{"es", .7f}}) && !l.vote(5000, G{{"es", 1.f}}) && l.language() == "pt");
    l.reset();
    CHECK(!l.add(1000, G{{"ky", .8f}}) && !l.add(1900, G{{"ky", .8f}}) && !l.add(0, {}) && l.language().empty());
    for (int i = 0; i < 9; ++i) CHECK(!l.add(9000, G{{"other", .7f}, {"en", .1f}}));
    CHECK(!l.vote(4900, G{{"other", .46f}, {"nl", .08f}, {"en", .07f}}) && !l.vote(5000, G{{"en", .42f}, {"other", .27f}, {"sv", .1f}}));
    CHECK(!l.vote(1000, G{{"ru", 1.f}}) && l.vote(4700, G{{"en", .43f}, {"other", .43f}}) && l.language() == "en");

    // Todo código que o detector dá tem um pacote, ou nenhum; e cada idioma está num só.
    CHECK(tinyCode("zh") == "zh-Hans" && tinyCode("nn") == "no-Nynorsk" && tinyCode("no") == "no" && tinyCode("ku-Sorani") == "ku-Sorani");
    CHECK(tinyCode("uz") == "uz-Latn" && tinyCode("sr") == "sr" && tinyCode("ar") == "ar" && tinyCode("ca").empty());
    CHECK(tinyPackOf("pt") == "en-es-it-pt" && tinyPackOf("en") == "en-ru-uk" && tinyPackOf("bn") == "bn" && tinyPackOf("xx").empty());
    std::set<std::string> ids, languages;
    for (const auto& f : tinyPacks()) {
        CHECK(ids.insert(f.id).second && !f.languages.empty() && f.bytes > 25'000'000 && f.bytes < 45'000'000 && f.sha256.size() == 64);
        for (const auto& x : f.languages) CHECK(languages.insert(x).second);
    }
    CHECK(ids.size() == 37 && tinyBase().size() == 2);
    for (const char* x : {"pt", "en", "es", "fr", "de", "it", "tr", "ru", "zh-Hans"}) CHECK(languages.count(x));
    CHECK(std::set<std::string>(std::begin(kTinyReasons), std::end(kTinyReasons)).size() == 5);
}

// O TinyASR na versão de mentira: nada sem pedido, pacote pronto fica, e o que falta aparece.
static void testTinyFake() {
    int64_t t = 0;
    FakeSubtitleService::Options o;
    o.nowMs = [&] { return t; };
    o.prepareMs = 1000; o.testMs = 500; o.tinyPackMs = 100; o.tinyDetectMs = 1000; o.tinyDetects = "fr";
    FakeSubtitleService s(o);
    s.setSource(1);
    s.useTiny("auto");
    CHECK(!s.tiny().inUse && s.tiny().packs.size() == 37 && s.tiny().missingBytes == s.tiny().allBytes);
    s.downloadAllTiny();
    t += 350;
    CHECK(s.busy() && s.tiny().step == TinyStatus::Step::Downloading && s.tiny().donePacks == 3 && s.tiny().totalPacks == 37);
    s.cancelTask();
    CHECK(!s.busy() && s.tiny().step == TinyStatus::Step::Idle && s.tiny().baseBytes == 0);
    int here = 0;
    for (const auto& p : s.tiny().packs) here += p.installed;
    CHECK(here == 3);
    s.removeTiny("fr-de");
    s.useTiny("fr");
    CHECK(!s.tiny().inUse);
    s.downloadTiny("zh");   // código curto, como o do detector
    t += 100;
    CHECK(s.busy());
    t += 500;
    s.useTiny("zh");
    CHECK(s.tiny().inUse && s.tiny().active && s.tiny().language == "zh-Hans");
    o.tinyInstalled.clear();
    FakeSubtitleService b(o);   // só a base: "auto" já vale
    b.downloadTiny("auto");
    t += 100;
    CHECK(b.busy());
    t += 500;
    b.useTiny("auto");
    CHECK(b.tiny().inUse && b.tiny().language == "auto" && b.tiny().baseBytes == 0);
    s.useTiny("auto");
    s.setEnabled(true);
    t += 1500;
    CHECK(s.tiny().inUse && s.tiny().detected.empty());
    t += 1000;
    CHECK(s.tiny().detected == "fr" && s.tiny().missing == "fr" && s.caption().text.empty());
    s.downloadTiny("fr");
    t += 100;
    CHECK(s.tiny().step == TinyStatus::Step::Testing);
    t += 500;
    CHECK(s.tiny().step == TinyStatus::Step::Idle && s.tiny().missing.empty() && !s.busy());
    s.chooseModel(ModelKind::Speech, "");
    CHECK(!s.tiny().inUse && !s.tiny().active);
    o.tinyInstalled = {"fr-de"};
    o.tinyBroken = true;   // continua sendo a escolha, mas quem ouve é o padrão
    FakeSubtitleService d(o);
    d.setSource(1);
    d.useTiny("auto");
    d.setEnabled(true);
    t += 500;
    CHECK(d.tiny().inUse && d.tiny().active);
    t += 4000;
    CHECK(d.tiny().inUse && !d.tiny().active && d.tiny().reasonKey == "subtitles.tiny.failed" && d.tiny().missing.empty());
    CHECK(d.status().state == SubtitleService::State::Listening);
    d.setEnabled(false);   // religar tenta o TinyASR de novo
    CHECK(d.tiny().active);
}

static void testPhrases() {
    CHECK(withoutUnknown("пять 61<unk> в более") == "пять 61 в более");
    CHECK(withoutUnknown("il 50 <unk> degli") == "il 50 degli" && withoutUnknown("il 50 <unk>, poi <unk>.") == "il 50, poi.");
    CHECK(withoutUnknown("de 50<unk>60") == "de 50 60" && withoutUnknown("<unk><unk>").empty());
    CHECK(withoutUnknown("a < b <un") == "a < b <un" && withoutUnknown("百分之<unk>五") == "百分之五");
    PhraseSplitter s(84);
    auto p = s.update("Good eve", 320, false);
    CHECK(p.size() == 1 && !p[0].final && textOf(p[0].units) == "Good eve" && p[0].units[0].start == 70);
    p = s.update("Good evening everyone. The news", 1280, false);
    CHECK(p.size() == 2 && p[0].final && textOf(p[0].units) == "Good evening everyone." && textOf(p[1].units) == "The news");
    CHECK(p[0].units[1].start == 190 && p[0].units[1].end == 1280 && p[1].units[0].start > 1030 && p[1].units[1].end <= 1280);
    p = s.update("Good evening everyone. The news starts", 1600, true);
    CHECK(p.size() == 1 && p[0].final && textOf(p[0].units) == "The news starts");
    CHECK(s.update("", 2000, true).empty());

    // Fala sem pontuação nem pausa: cada frase cabe, e nada se perde nem se repete.
    std::string joined, partial;
    for (int i = 0; i < 90; ++i) {
        partial += (i ? " palavra" : "palavra") + std::to_string(i);
        for (auto& x : s.update(partial, 320 * i, i == 89)) {
            CHECK(columnsOf(textOf(x.units)) <= 84);
            if (x.final) joined += (joined.empty() ? "" : " ") + textOf(x.units);
        }
    }
    CHECK(joined == partial);

    // A vírgula é preferida como lugar de cortar.
    PhraseSplitter c(40);
    p = c.update("one two three four five six, seven eight nine ten eleven", 320, false);
    CHECK(p.size() == 2 && textOf(p[0].units) == "one two three four five six,");

    // Fluxo reaberto um pouco antes: o que já virou frase não se repete.
    PhraseSplitter r(84);
    r.reset(700);
    CHECK(r.update("one two", 640, false).empty());
    p = r.update("one two three four", 960, false);
    CHECK(p.size() == 1 && textOf(p[0].units) == "three four");

    // Chinês, sem espaços: cada ideograma entra na sua hora, com a pontuação junto.
    PhraseSplitter z(84);
    p = z.update("新闻现在", 1000, false);
    CHECK(p.size() == 1 && p[0].units.size() == 4 && p[0].units[2].start == 870);
    p = z.update("新闻现在开始。请看", 2000, false);
    CHECK(p.size() == 2 && p[0].units.size() == 6 && p[0].units[2].start == 870 && p[0].units[4].start == 1750);
    CHECK(p[0].units[5].text == "始。" && textOf(p[1].units) == "请看");
    std::string longZh;
    for (int i = 0; i < 100; ++i) longZh += "新";
    z.reset();
    for (auto& x : z.update(longZh, 30000, true)) CHECK(columnsOf(textOf(x.units)) <= 84 && x.final);
}

static void testLanguage() {
    CHECK(guessLanguage("O governo anunciou que não vai aumentar o imposto") == "pt");
    CHECK(guessLanguage("El gobierno anunció que no va a subir los impuestos") == "es");
    CHECK(guessLanguage("The government announced that it will not raise the tax") == "en");
    CHECK(guessLanguage("Le gouvernement a annoncé qu'il ne va pas augmenter les impôts") == "fr");
    CHECK(guessLanguage("Die Regierung hat angekündigt, dass sie die Steuern nicht erhöht") == "de");
    CHECK(guessLanguage("Il governo ha annunciato che non aumenta le tasse per il cittadino") == "it");
    CHECK(guessLanguage("Hükümet vergiyi artırmayacak ve bu karar çok önemli bir adım") == "tr");
    CHECK(guessLanguage("Сильные дожди унесли жизни") == "ru");
    CHECK(guessLanguage("法院还认为被告曹某") == "zh");
    CHECK(guessLanguage("Dmitri Peskov").empty() && guessLanguage("").empty());

    LanguageLock l;
    CHECK(!l.add("El gobierno anunció que no va a subir los impuestos en la capital", "pt-PT") && l.locked().empty());
    CHECK(l.add("La policía de la ciudad dice que el hombre es muy conocido", "") && l.locked() == "es");
    // Frase solta em outro idioma, várias vezes, com espanhol no meio: não troca.
    for (int i = 0; i < 6; ++i) {
        CHECK(!l.add("The government announced that it will not raise the tax", "en-US"));
        CHECK(!l.add("La policía de la ciudad dice que el hombre es muy conocido", ""));
    }
    // Trecho curto com rótulo errado: não conta.
    for (int i = 0; i < 20; ++i) CHECK(!l.add("Bueno vale", "hu-HU"));
    // Outro programa: troca.
    CHECK(!l.add("The government announced that it will not raise the tax", ""));
    CHECK(l.add("They said that this is the first time he has been here", "") && l.locked() == "en");
    l.reset();
    CHECK(l.locked().empty());
}

static void testPages() {
    Pages p;
    SourcePhrase s;
    s.phrase = 4; s.target = "pt"; s.text = "a b c d"; s.pts = {100, 200, 300, 400};
    CHECK(p.add(s, "Boa noite").empty());                      // ainda não se confirmou
    auto u = p.add(s, "Boa noite, a todos");
    CHECK(u.size() == 1 && u[0].text == "Boa");                // a última que se confirmou ainda pode mudar
    u = p.add(s, "Boa noite a todos");
    CHECK(u.size() == 1 && u[0].text == "Boa noite a" && !u[0].final && u[0].phrase == 32 && u[0].translated);
    CHECK(u[0].marks.size() == 3 && u[0].marks[0].pts == 100);
    CHECK(p.add(s, "Boa tarde a todos").empty());              // mudou de ideia: a tela não encolhe
    p.add(s, "Boa noite a todos vocês");
    u = p.add(s, "Boa noite a todos vocês aqui");
    CHECK(u.size() == 1 && u[0].text == "Boa noite a todos");
    CHECK(p.shown(4) == u[0].text && p.shown(99).empty());
    s.final = true;
    u = p.add(s, "Boa tarde, senhoras e senhores");
    CHECK(u.size() == 1 && u[0].text == "Boa tarde, senhoras e senhores" && u[0].final && u[0].marks.back().pts <= 400);

    // Tradução longa: páginas que cabem, seguidas, sem perder nada.
    std::string all, joined;
    for (int i = 0; i < 30; ++i) all += (i ? " palavra" : "palavra") + std::to_string(i);
    s.phrase = 5;
    u = p.add(s, all);
    CHECK(u.size() >= 3);
    for (size_t i = 0; i < u.size(); ++i) {
        CHECK(columnsOf(u[i].text) <= kMaxCaptionColumns && u[i].phrase == 40 + i && u[i].final);
        joined += (i ? " " : "") + u[i].text;
    }
    CHECK(joined == all);

    // A página pronta não volta enquanto a frase cresce, e a repetida também não.
    s.phrase = 6; s.final = false;
    std::map<uint64_t, int> ready;
    std::string grown = "Uma primeira parte bem comprida desta frase traduzida,";
    for (int i = 0; i < 12; ++i) {
        grown += " mais" + std::to_string(i);
        for (const auto& x : p.add(s, grown)) ready[x.phrase] += x.final;
    }
    CHECK(ready.size() >= 2 && ready[48] == 1);
    s.final = true;
    CHECK(!p.add(s, grown).empty() && p.add(s, grown).empty());

    // Texto que já está na tela não encolhe quando chega uma versão nova.
    Timeline t;
    PhraseUpdate a;
    a.phrase = 1; a.translated = true; a.text = "Boa noite a"; a.marks = {{3, 0}, {9, 0}, {11, 0}};
    t.add(a);
    CHECK(t.at(10).text == "Boa noite a");
    a.text = "Boa noite para todos"; a.marks = {{3, 0}, {9, 0}, {14, 50}, {20, 90}};
    t.add(a);
    CHECK(t.at(20).text == "Boa noite a" && t.at(60).text == "Boa noite para" && t.at(95).text == "Boa noite para todos");
}

static void testTimeline() {
    auto phrase = [](uint64_t id, const std::string& text, int64_t start, int64_t each, bool final) {
        PhraseUpdate u;
        u.phrase = id; u.text = text; u.final = final; u.language = "en";
        for (size_t i = 1; i <= text.size(); ++i)
            if (i == text.size() || text[i] == ' ') { u.marks.push_back({uint32_t(i), start}); start += each; }
        u.stable = uint32_t(text.size());
        return u;
    };
    const int64_t ms = 1000;
    Timeline t;
    t.add(phrase(1, "one two three", 1000 * ms, 300 * ms, true));
    CHECK(t.at(999 * ms).text.empty());                       // ainda não foi ouvida
    CHECK(t.at(1000 * ms).text == "one" && !t.at(1000 * ms).final);
    CHECK(t.at(1650 * ms).text == "one two three" && t.at(1650 * ms).final);
    t.add(phrase(2, "four five", 1700 * ms, 300 * ms, false));
    CHECK(t.at(1700 * ms).phrase == 1);                       // dá tempo de ler
    CHECK(t.at(1900 * ms).text == "four");
    t.add(phrase(1, "atrasada", 0, 0, true));
    CHECK(t.at(1950 * ms).phrase == 2);                       // o que já saiu não volta
    t.add(phrase(2, "four five six", 1700 * ms, 300 * ms, true));
    CHECK(t.at(2300 * ms).text == "four five six");
    CHECK(t.at(9000 * ms).text.empty() && t.at(1800 * ms).text.empty());

    // Tradução: a versão antiga fica até a hora da nova, sem piscar.
    auto translated = [](uint64_t id, const char* text, int64_t pts, bool final) {
        PhraseUpdate u;
        u.phrase = id; u.text = text; u.final = final; u.translated = true;
        u.marks = {{uint32_t(u.text.size()), pts}};
        return u;
    };
    t.clear();
    t.add(translated(5, "Boa", 100 * ms, false));
    t.add(translated(5, "Boa noite", 500 * ms, true));
    CHECK(t.at(200 * ms).text == "Boa" && t.at(500 * ms).text == "Boa noite");

    // Tudo chega atrasado e de uma vez: mostra o mais novo, sem fila.
    t.clear();
    for (uint64_t i = 1; i <= 6; ++i) t.add(phrase(i, "frase numero " + std::to_string(i), 0, 0, true));
    CHECK(t.at(5000 * ms).phrase >= 5);

    // Fala parada no meio some, e volta se continuar.
    t.clear();
    t.add(phrase(1, "um dois", 0, 0, false));
    CHECK(!t.at(0).text.empty() && t.at(7000 * ms).text.empty());
    t.add(phrase(1, "um dois tres", 7100 * ms, 0, false));
    CHECK(t.at(7200 * ms).text == "um dois tres");
}

static void testProtocol() {
    HANDLE r = nullptr, w = nullptr;
    CHECK(CreatePipe(&r, &w, nullptr, 1 << 16));
    PhraseUpdate u;
    u.source = 7; u.phrase = 9; u.final = true; u.stable = 3; u.language = "zh"; u.text = "新闻"; u.marks = {{3, 10}, {6, 20}};
    CHECK(pack(u).send(w));
    Message m;
    CHECK(Message::read(r, m) && m.type == Msg::Phrase);
    const PhraseUpdate v = unpackPhrase(m);
    CHECK(m.ok && v.source == 7 && v.phrase == 9 && v.final && !v.translated && v.text == u.text && v.marks.size() == 2 && v.marks[1].pts == 20);
    m.data.resize(12);   // mensagem cortada não lê fora do limite
    m.at = 0; m.ok = true;
    unpackPhrase(m);
    CHECK(!m.ok);
    CloseHandle(w);
    CHECK(!Message::read(r, m));
    CloseHandle(r);
}

// Um .gguf de mentira, montado campo a campo.
struct GgufMaker {
    std::string data, keys;
    uint64_t    count = 0;
    static std::string n32(uint32_t v) { return std::string(reinterpret_cast<const char*>(&v), 4); }
    static std::string n64(uint64_t v) { return std::string(reinterpret_cast<const char*>(&v), 8); }
    static std::string str(const std::string& s) { return n64(s.size()) + s; }
    GgufMaker& text(const std::string& k, const std::string& v) { keys += str(k) + n32(8) + str(v); ++count; return *this; }
    GgufMaker& num(const std::string& k, uint32_t v) { keys += str(k) + n32(4) + n32(v); ++count; return *this; }
    GgufMaker& list(const std::string& k, const std::vector<std::string>& v) {
        keys += str(k) + n32(9) + n32(8) + n64(v.size());
        for (const auto& s : v) keys += str(s);
        ++count;
        return *this;
    }
    std::string make() const {
        const std::string head = "GGUF" + n32(3) + n64(1) + n64(count) + keys + str("peso") + n32(1) + n64(64) + n32(0) + n64(0);
        return head + std::string(600, 'x');
    }
};

static void testModelFile() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / L"dfiptv_ação_Тест_模型";
    fs::create_directories(dir);
    const fs::path file = dir / L"módelo 模.gguf";
    const auto read = [&](const std::string& bytes) {
        { std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes; }
        return ModelFile::read(file);
    };
    const auto put = [&](const wchar_t* name, const std::string& bytes) { std::ofstream(dir / name, std::ios::binary | std::ios::trunc) << bytes; };
    const auto chat = GgufMaker().text("general.architecture", "llama").text("general.name", "Meu").text("tokenizer.chat_template", "{{x}}")
                          .list("tokenizer.ggml.tokens", {"a", "b"}).list("general.languages", {"en", "Portuguese"});
    auto m = read(chat.make());
    CHECK(m.unfit().empty() && m.name == "Meu" && m.bytes == fs::file_size(file));
    // Nenhum tipo é recusado aqui: quem decide é quem abre o modelo.
    for (const char* kind : {"llama", "whisper", "qwen3_asr", "asr", "inventado"}) CHECK(read(GgufMaker().text("general.architecture", kind).make()).unfit().empty());
    CHECK(!read(GgufMaker().text("general.architecture", "asr").make()).onLlama() && read(GgufMaker().text("general.architecture", "whisper").make()).onLlama() && !ModelFile{}.onLlama());
    CHECK(read("lmgg antigo").unfit() == "subtitles.model.not_gguf");
    {   // dividido: vale o tamanho de todas as partes, e faltar uma é estar incompleto
        const auto part = GgufMaker(chat).num("split.count", 2).make();
        put(L"парт-00001-of-00002.gguf", part);
        CHECK(ModelFile::read(dir / L"парт-00001-of-00002.gguf").unfit() == "subtitles.model.not_gguf");
        put(L"парт-00002-of-00002.gguf", "resto");
        m = ModelFile::read(dir / L"парт-00001-of-00002.gguf");
        CHECK(m.unfit().empty() && m.bytes == part.size() + 5 && ModelFile::partsOf(file).size() == 1);
    }

    // Qwen3-ASR e o arquivo que ouve por ele.
    const auto qwen = GgufMaker().text("general.architecture", "qwen3vl").text("tokenizer.chat_template", "...<asr_text>...").num("qwen3vl.embedding_length", 2048);
    const auto mmproj = GgufMaker().text("general.architecture", "clip").num("clip.has_audio_encoder", 1).text("clip.audio.projector_type", "qwen3a");
    m = read(qwen.make());
    CHECK(m.asrText && m.onLlama() && m.unfit().empty());
    CHECK(read(mmproj.make()).unfit() == "subtitles.model.is_companion");
    CHECK(m.findCompanion(file).empty());
    put(L"mmproj-outro.gguf", GgufMaker(mmproj).num("clip.audio.projection_dim", 1024).make());   // o do 0.6B
    put(L"mmproj-imagem.gguf", GgufMaker().text("general.architecture", "clip").num("clip.has_vision_encoder", 1).text("clip.projector_type", "qwen3vl_merger").num("clip.audio.projection_dim", 2048).make());
    CHECK(m.findCompanion(file).empty());
    put(L"MMPROJ-Тест.gguf", GgufMaker(mmproj).num("clip.audio.projection_dim", 2048).make());
    CHECK(m.findCompanion(file).filename() == L"MMPROJ-Тест.gguf");
    // Qualquer jeito de ouvir, e "mmproj" em qualquer lugar do nome: ganha o mais parecido, mesmo maior.
    put(L"módelo 模.mmproj-Q8_0.gguf", GgufMaker().text("general.architecture", "clip").num("clip.has_audio_encoder", 1).text("clip.audio.projector_type", "gemma4a").num("clip.audio.projection_dim", 2048).text("sobra", std::string(300, 'x')).make());
    CHECK(m.findCompanion(file).filename() == L"módelo 模.mmproj-Q8_0.gguf");
    put(L"mmproj-módelo 模.gguf", GgufMaker(mmproj).num("clip.audio.projection_dim", 2048).make());   // tão parecido quanto, e menor
    CHECK(m.findCompanion(file).filename() == L"mmproj-módelo 模.gguf");

    // Cortado em qualquer ponto antes dos pesos, ou com lixo no meio: recusa, sem cair.
    const std::string good = chat.make();
    for (size_t n = 0; n + 600 <= good.size(); n += 3) CHECK(!read(good.substr(0, n)).unfit().empty());
    for (size_t at = 4; at < good.size() - 600; at += 5) {
        std::string bad = good;
        for (size_t k = 0; k < 4; ++k) bad[at + k] = '\xFF';
        read(bad);
    }
    CHECK(read("<html>nao e modelo</html>").unfit() == "subtitles.model.not_gguf");
    CHECK(ModelFile::read(dir).unfit() == "subtitles.model.unreadable");
    CHECK(ModelFile::read(dir / L"nada.gguf").unfit() == "subtitles.model.unreadable");
    fs::remove_all(dir);
}

// Corte do som em trechos, com "fala" feita de tom e silêncio.
static void testCutter() {
    using Cut = SpeechCutter;
    struct Got { double begin, end, at; bool final; };
    const auto run = [](const std::vector<std::pair<double, float>>& parts, float noise) {
        Cut cut;
        std::vector<Got> got;
        double now = 0;
        unsigned seed = 1;
        size_t n = 0;
        for (const auto& [seconds, level] : parts)
            for (int step = 0; step < int(seconds * 1000 / 320); ++step) {
                std::vector<float> a(Cut::kRate * 320 / 1000);
                for (auto& x : a) { seed = seed * 1103515245 + 12345; x = level * std::sin(float(n++) * .1f) + noise * (float(seed >> 16 & 0x7FFF) / 16384.f - 1); }
                cut.push(a.data(), a.size());
                now += .32;
                for (Cut::Piece p; cut.next(p);) {
                    CHECK(p.end > p.begin && p.end <= cut.audio().size());
                    got.push_back({double(cut.start()) / Cut::kRate, double(cut.start() + int64_t(p.end)) / Cut::kRate, now, p.final});
                    if (p.final) cut.done(p);
                }
            }
        return got;
    };
    CHECK(run({{10, 0.f}}, .001f).empty());   // só chiado
    for (const float noise : {0.f, .004f}) {
        const auto g = run({{2, 0.f}, {3.2, .2f}, {1.6, 0.f}, {2.56, .2f}, {1.6, 0.f}}, noise);
        int finals = 0;
        double end = 0;
        for (const auto& x : g) {
            CHECK(x.begin >= end - .001 && x.at - x.end < .33);   // nunca repete som de frase já fechada
            if (x.final) { ++finals; end = x.end; }
        }
        CHECK(finals == 2 && g.size() >= 5 && g.front().begin > 1.4 && g.front().begin <= 2.0 && g.front().at < 3.7);
    }
    // Sem pausa nenhuma: corta sozinho, no ponto baixo, sem perder nem repetir som.
    const auto g = run({{1, 0.f}, {10, .2f}, {.32, .02f}, {20, .2f}, {1.6, 0.f}}, .001f);
    double end = -1;
    int finals = 0;
    for (const auto& x : g) {
        CHECK(x.end - x.begin < 12.5);
        if (!x.final) continue;
        if (end >= 0) CHECK(std::abs(x.begin - end) < .001);
        if (!finals++) CHECK(x.end > 10 && x.end < 13);
        end = x.end;
    }
    CHECK(finals >= 3);

    // Palavras que chegam várias de uma vez não têm pausa entre si, e a frase não se parte.
    for (const bool steady : {false, true}) {
        PhraseSplitter p(120);
        p.update("um dois três quatro cinco", 2000, false, steady);
        CHECK((p.update("um dois três quatro cinco seis sete", 4000, false, steady).size() == 1) == steady);
        const auto end = p.update("um dois três quatro cinco seis sete", 4500, true, steady);
        CHECK(end.back().final && (textOf(end.back().units) == "um dois três quatro cinco seis sete") == steady);
    }

    {   // a vírgula vira ponto só no fim: a frase segue inteira; com o ponto na hora, corta
        PhraseSplitter p(120);
        p.update("Gadi foi acusado de anular o ataque, uma versão que ele", 6000, false, true);
        CHECK(p.update("Gadi foi acusado de anular o ataque. Uma versão que ele nega.", 9000, true, true).size() == 1);
        p.update("Gadi foi acusado de anular o", 6000, false, true);
        CHECK(p.update("Gadi foi acusado de anular o ataque. Uma versão", 7000, false, true).size() == 2);
    }

    const auto a = AsrAnswer::read("language Portuguese<asr_text>Boa noite. \n");
    CHECK(a.language == "Portuguese" && a.text == "Boa noite.");
    CHECK(AsrAnswer::read("language None<asr_text>").text.empty() && AsrAnswer::read("language None<asr_text>").language.empty());
    CHECK(AsrAnswer::read("só texto").text == "só texto" && AsrAnswer::read("language Chinese,English<asr_text>x").language == "Chinese");

    // Os que não têm formato próprio.
    CHECK(plainSpeech("\n\"Habari za\nasubuhi.\"\n", true) == "Habari za asubuhi." && plainSpeech("“Olá.”", true) == "Olá.");
    CHECK(plainSpeech("\"Habari za", false) == "Habari za" && plainSpeech("Habari za asubuhi.\"", true) == "Habari za asubuhi.");
    CHECK(plainSpeech("\"Sim\", disse ele.", true) == "\"Sim\", disse ele." && plainSpeech("Ele disse \"sim\"", true) == "Ele disse \"sim\"");
    CHECK(plainSpeech("<think>hmm\n</think>\n\nBoa noite", true) == "Boa noite" && plainSpeech("hmm</think>Boa noite", true) == "Boa noite" && plainSpeech("<think>sem fim", true).empty());
    CHECK(closesThinking("<|im_start|>assistant\n<think>\n") == "\n</think>\n\n" && closesThinking("<think>\n\n</think>\n\n").empty() && closesThinking("assistant\n").empty());
    CHECK(emptyThinking("\n<think>\nOkay") == "<think>\n\n</think>\n\n" && emptyThinking("Boa noite").empty());
    CHECK(joined("Boa", " noite") == "Boa noite" && joined("Boa", "noite") == "Boa noite" && joined("Boa", ", sim") == "Boa, sim" && joined("今天，", "天气") == "今天，天气" && joined("", "x") == "x");
    CHECK(agreed("Boa noite a tod", "Boa noite a todos") == "Boa noite a" && agreed("Boa noite", "Boa noite a") == "Boa noite" && agreed("Boa", "Boas").empty());
    CHECK(agreed("今天天气", "今天下雨") == "今天" && agreed("", "Boa").empty() && agreed("Mas ele", "Ela").empty());
}

// Os estados que a tela mostra ao escolher modelo e ao atualizar o llama.cpp.
static void testModelsAndUpdate() {
    using Test = ModelStatus::Test;
    using Step = RuntimeStatus::Step;
    int64_t t = 1000;
    FakeSubtitleService::Options o;
    o.nowMs = [&] { return t; };
    {
        FakeSubtitleService s(o);
        const auto model = [&] { return s.model(ModelKind::Translate); };
        s.setEnabled(true);
        t += o.prepareMs;
        CHECK(s.status().state == Svc::Listening && model().chosen.empty() && model().test == Test::None && !s.busy());
        s.chooseModel(ModelKind::Translate, "D:/Modelos/ação/not_gguf.gguf");
        CHECK(s.busy() && model().test == Test::Testing && s.status().state == Svc::Preparing);
        s.chooseModel(ModelKind::Speech, "D:/x.gguf");   // um pedido de cada vez
        CHECK(s.model(ModelKind::Speech).test == Test::None);
        t += o.testMs;
        CHECK(!s.busy() && model().test == Test::Rejected && model().reasonKey == "subtitles.model.not_gguf" && model().chosen.empty());
        t += o.prepareMs;
        CHECK(s.status().state == Svc::Listening);
        s.chooseModel(ModelKind::Translate, "D:\\Modelos\\meu.gguf");
        t += o.testMs;
        CHECK(model().test == Test::Accepted && model().chosen == "D:\\Modelos\\meu.gguf");
        s.chooseModel(ModelKind::Translate, "D:/outro.gguf");
        s.cancelTask();
        CHECK(!s.busy() && model().test == Test::None && !model().chosen.empty());   // cancelar mantém o que valia
        s.chooseModel(ModelKind::Translate, "");
        CHECK(model().chosen.empty() && !s.busy());
    }
    {   // modelo que precisa de um segundo arquivo
        FakeSubtitleService s(o);
        const auto speech = [&] { return s.model(ModelKind::Speech); };
        s.chooseCompanion(ModelKind::Speech, "D:/m/mmproj.gguf");   // ninguém pediu: ignora
        CHECK(speech().test == Test::None && !s.busy());
        s.chooseModel(ModelKind::Speech, "D:/m/needs_companion.gguf");
        t += o.testMs;   // primeiro abre, para ver se ouve sozinho
        CHECK(speech().test == Test::NeedsCompanion && speech().reasonKey.empty() && !s.busy() && !speech().companionHint.empty() && speech().chosen.empty());
        s.chooseCompanion(ModelKind::Speech, "D:/m/companion_wrong.gguf");
        CHECK(speech().test == Test::NeedsCompanion && speech().reasonKey == "subtitles.model.companion_wrong");
        s.cancelTask();
        CHECK(speech().test == Test::None && speech().testing.empty() && speech().reasonKey.empty());
        s.chooseModel(ModelKind::Speech, "D:/m/needs_companion.gguf");
        t += o.testMs;
        s.chooseCompanion(ModelKind::Speech, "D:/m/mmproj.gguf");
        CHECK(speech().test == Test::Testing && s.busy() && speech().companionHint.empty() && !s.runtime().speechToo);
        t += o.testMs;
        CHECK(speech().test == Test::Accepted && speech().companion == "D:/m/mmproj.gguf" && speech().takesCompanion && s.runtime().speechToo);
        s.chooseCompanion(ModelKind::Speech, "D:/m/companion_wrong.gguf");   // trocar o que está em uso
        CHECK(speech().test == Test::NeedsCompanion && speech().companion == "D:/m/mmproj.gguf");
        s.cancelTask();
        s.chooseCompanion(ModelKind::Speech, "D:/m/mmproj-2.gguf");
        t += o.testMs;
        CHECK(speech().chosen == "D:/m/needs_companion.gguf" && speech().companion == "D:/m/mmproj-2.gguf");
        s.chooseModel(ModelKind::Speech, "D:\\m\\with_companion.gguf");
        t += o.testMs;
        CHECK(speech().companion == "D:\\m\\mmproj-with_companion.gguf");
        s.chooseModel(ModelKind::Speech, "D:/m/outro.gguf");
        t += o.testMs;
        CHECK(speech().chosen == "D:/m/outro.gguf" && speech().companion.empty() && speech().takesCompanion && s.runtime().speechToo);
        s.chooseCompanion(ModelKind::Speech, "D:/m/mmproj.gguf");   // ouve sozinho, mas aceita um
        t += o.testMs;
        CHECK(speech().test == Test::Accepted && speech().companion == "D:/m/mmproj.gguf");
        s.chooseModel(ModelKind::Speech, "D:/m/nemo.gguf");
        t += o.testMs;
        CHECK(speech().chosen == "D:/m/nemo.gguf" && !speech().takesCompanion && !s.runtime().speechToo);
        s.chooseCompanion(ModelKind::Speech, "D:/m/mmproj.gguf");
        CHECK(!s.busy());
    }
    {
        FakeSubtitleService s(o);
        s.downloadUpdate();   // sem procurar antes: ignora
        CHECK(s.runtime().step == Step::Idle);
        s.findUpdate();
        t += o.checkMs;
        CHECK(s.runtime().step == Step::Available && s.runtime().found == "b13729" && !s.busy());
        s.downloadUpdate();
        t += o.downloadMs / 2;
        CHECK(s.runtime().step == Step::Downloading && s.runtime().doneBytes > 0 && s.runtime().doneBytes < s.runtime().foundBytes);
        s.cancelTask();
        CHECK(s.runtime().step == Step::Available && s.runtime().current == "b13723");
        s.downloadUpdate();
        t += o.downloadMs;
        CHECK(s.runtime().step == Step::Testing);
        t += o.testMs;
        CHECK(s.runtime().step == Step::Updated && s.runtime().current == "b13729" && s.runtime().original == "b13723");
        s.restoreOriginal();
        CHECK(s.runtime().current == "b13723" && !s.busy());
    }
    // Falta de memória na placa e lentidão não recusam, nem o que o app recusava pelo tipo.
    for (const char* name : {"memory.gguf", "too_slow.gguf", "not_speech.gguf", "warn_unknown.gguf"}) {
        FakeSubtitleService s(o);
        s.chooseModel(ModelKind::Speech, name);
        t += o.testMs;
        CHECK(s.model(ModelKind::Speech).test == Test::Accepted);
    }
    for (const char* key : kUpdateReasons) {
        o.updateFailWith = key;
        FakeSubtitleService s(o);
        s.findUpdate();
        t += o.checkMs;
        s.runtime();
        s.downloadUpdate();
        t += o.downloadMs;
        s.runtime();
        t += o.testMs;
        CHECK(s.runtime().step == Step::Failed && s.runtime().reasonKey == key && s.runtime().current == "b13723" && !s.busy());
    }
}

// O som de captação: equalização, volume e limitador.
static void testCapture() {
    using V = std::vector<float>;
    const auto tone = [](double hz, float level, int n = 16000) {
        V v(size_t(n), 0.f);
        for (size_t i = 0; i < v.size(); ++i) v[i] = level * float(std::sin(2 * 3.14159265358979 * hz * double(i) / 16000));
        return v;
    };
    const auto run = [](V v, int volume, bool cut, size_t block = 512, V* loose = nullptr) {
        CaptureFilter f;
        f.set(volume, cut);
        f.reset();
        V l(v.size());
        for (size_t at = 0; at < v.size(); at += block) f.run(v.data() + at, l.data() + at, std::min(block, v.size() - at));
        if (loose) *loose = l;
        return v;
    };
    const auto rms = [](const V& v) {   // da segunda metade: os filtros já assentaram
        double s = 0;
        for (size_t i = v.size() / 2; i < v.size(); ++i) s += double(v[i]) * v[i];
        return std::sqrt(s / double(v.size() - v.size() / 2));
    };
    const auto peak = [](const V& v) { float p = 0; for (const float x : v) p = std::max(p, std::abs(x)); return p; };
    const auto db = [&](double hz) { const V v = tone(hz, .1f); return 20 * std::log10(rms(run(v, 100, true)) / rms(v)); };

    V odd = tone(440, 1.4f);   // padrão: idêntico, mesmo acima de 1
    odd[7] = 1e-42f;
    CHECK(run(odd, 100, false) == odd);
    V twice = tone(440, .1f);
    for (auto& x : twice) x *= 2;
    CHECK(run(tone(440, .1f), 200, false) == twice);
    V loose;
    const V loud = run(tone(440, .8f), 500, true, 512, &loose);
    CHECK(peak(loud) <= .9501f && rms(loud) > .5 && peak(loose) > 2);
    CHECK(peak(run(tone(440, .8f), 500, false)) <= .9501f);

    CHECK(db(60) < -25 && db(100) < -15);
    CHECK(std::abs(db(1000)) < 1.5);
    CHECK(db(2500) > 3.5 && db(2500) < 6);
    CHECK(db(6000) > 2);

    for (const size_t block : {size_t(1), size_t(37), size_t(5120)}) CHECK(run(tone(300, .5f), 350, true, block) == run(tone(300, .5f), 350, true));

    // Ligar e desligar com o som correndo: sem degrau, e no fim volta a ser idêntico.
    {
        CaptureFilter f;
        V v = tone(200, .3f, 48000), l(v.size());
        const V was = v;
        f.run(v.data(), l.data(), 16000);
        f.set(300, true);
        f.run(v.data() + 16000, l.data(), 8000);
        f.set(100, false);
        f.run(v.data() + 24000, l.data(), 24000);
        float jump = 0;
        for (size_t i = 1; i < v.size(); ++i) jump = std::max(jump, std::abs(v[i] - v[i - 1]));
        CHECK(jump < .1f && !f.active());
        CHECK(std::equal(v.begin(), v.begin() + 16000, was.begin()) && std::equal(v.end() - 8000, v.end(), was.end() - 8000));
    }
    // Número estragado não fica preso no filtro.
    V bad = tone(1000, .1f);
    bad[100] = std::numeric_limits<float>::quiet_NaN();
    bad[200] = std::numeric_limits<float>::infinity();
    bad[300] = 1e30f;
    const V fine = run(bad, 200, true);
    CHECK(std::all_of(fine.begin(), fine.end(), [](float x) { return std::isfinite(x) && std::abs(x) <= .9501f; }) && rms(fine) > .1);

    // Silêncio, e depois um chiado baixo que, a 500%, passa do limiar: não fica como frase aberta.
    const auto openMs = [&](int volume, float noise, float voice) {
        V v(16000 * 24, 0.f);
        unsigned seed = 1;
        for (size_t i = 16000 * 2; i < v.size(); ++i) {
            seed = seed * 1103515245 + 12345;
            v[i] = noise * (float(seed >> 16 & 0x7FFF) / 16384.f - 1);
            if (i > 16000 * 10 && i / 3200 % 5) v[i] += voice * float(std::sin(double(i) * .15));   // 800 ms sim, 200 ms não
        }
        V l;
        v = run(v, volume, false, 512, &l);
        SpeechCutter cut;
        int early = 0, late = 0;
        for (size_t at = 0; at + 320 <= v.size(); at += 320) {
            cut.push(v.data() + at, 320, volume == 100 ? nullptr : l.data() + at);
            for (SpeechCutter::Piece p; cut.next(p);) if (p.final) cut.done(p);
            (at < 16000 * 10 ? early : late) += cut.speaking() ? 20 : 0;
        }
        return std::pair(early, late);
    };
    CHECK(openMs(100, .002f, 0).first == 0);
    CHECK(openMs(500, .002f, 0).first < 6500 && openMs(500, .002f, 0).second == 0);
    CHECK(openMs(500, .01f, .2f).second > 12000);   // a voz já alta, com o limitador trabalhando, ainda é ouvida
    CHECK(openMs(100, 0, .002f).second == 0 && openMs(500, 0, .002f).second > 12000);   // e a baixa demais passa a ser
}

int main() {
    testPhrases();
    testTinyText();
    testTinyLanguage();
    testTinyFake();
    testModelsAndUpdate();
    testModelFile();
    testCutter();
    testCapture();
    testLanguage();
    testPages();
    testTimeline();
    testProtocol();
    int64_t t = 1000;
    FakeSubtitleService::Options o;
    o.nowMs = [&] { return t; };

    {   // estados, frase crescendo e troca de canal
        FakeSubtitleService s(o);
        CHECK(s.status().state == Svc::Off && !s.processRunning());
        s.setSource(1);
        s.setEnabled(true);
        CHECK(s.status().state == Svc::Preparing && s.processRunning());
        t += 1500;
        CHECK(s.status().state == Svc::Listening && s.caption().text.empty());
        t += 700;
        const Caption first = s.caption();
        CHECK(!first.text.empty() && !first.final && first.translated && first.spokenLanguage == "en" && first.source == 1);
        t += 180;
        const Caption second = s.caption();
        CHECK(second.phrase == first.phrase && second.revision > first.revision);
        CHECK(second.text.size() > first.text.size() && second.text.rfind(first.text, 0) == 0);
        CHECK(first.stableBytes == 0 && second.stableBytes == first.text.size());
        t += 3000;
        CHECK(s.caption().final && s.caption().stableBytes == s.caption().text.size());

        s.setSource(2);
        CHECK(s.caption().text.empty() && s.caption().source == 2 && s.caption().revision > second.revision);
        t += 700;
        CHECK(!s.caption().text.empty());
        s.setSource(0);
        CHECK(s.caption().text.empty());
        s.setEnabled(false);
        CHECK(s.status().state == Svc::Off && s.caption().text.empty() && !s.processRunning());
    }
    {   // com a fonte e o plugin do player
        unsigned source = 5;
        bool plugin = false;
        o.audio.source = [&] { return source; };
        o.audio.available = [&] { return plugin; };
        FakeSubtitleService s(o);
        CHECK(!s.installed() && s.packageInstalled());
        s.setEnabled(true);
        CHECK(s.status().state == Svc::Unavailable && !s.processRunning());
        plugin = true;
        CHECK(s.installed());
        t += 5000;
        s.caption();
        t += 700;
        CHECK(!s.caption().text.empty() && s.caption().source == 5);
        source = 6;
        CHECK(s.caption().text.empty());
        o.audio = {};
    }
    {   // pacote e erro
        o.packageInstalled = false;
        FakeSubtitleService s(o);
        CHECK(s.status().state == Svc::Off && !s.packageInstalled());
        s.setEnabled(true);
        CHECK(s.status().state == Svc::MissingPackage && !s.processRunning());
        s.setPackageInstalled(true);
        CHECK(s.status().state == Svc::Preparing);
        o.packageInstalled = true;
        o.failWith = "subtitles.error.crashed";
        FakeSubtitleService e(o);
        e.setEnabled(true);
        t += 2000;
        CHECK(e.status().state == Svc::Error && e.status().errorKey == o.failWith);
        o.failWith.clear();
    }
    // nove idiomas: UTF-8 nunca cortado, dentro do limite, com e sem tradução
    for (const char* lang : {"pt", "en", "es", "fr", "de", "it", "tr", "ru", "zh"}) {
        FakeSubtitleService s(o);
        s.setTargetLanguage(lang);
        s.setSource(1);
        s.setEnabled(true);
        std::set<uint64_t> phrases;
        bool same = false;
        for (int i = 0; i < 300; ++i, t += 100) {
            const Caption c = s.caption();
            if (c.text.empty()) continue;
            phrases.insert(c.phrase);
            same |= !c.translated && c.spokenLanguage == lang;
            CHECK(columns(c.text) <= kMaxCaptionColumns);
            size_t need = 0;
            for (unsigned char ch : c.text) {
                if (need) { CHECK((ch & 0xC0) == 0x80); --need; }
                else need = ch < 0x80 ? 0 : ch < 0xE0 ? 1 : ch < 0xF0 ? 2 : 3;
            }
            CHECK(need == 0);
        }
        CHECK(phrases.size() >= 3 && same);
    }
    std::puts(g_fail ? "FALHOU: legendas" : "OK: legendas");
    return g_fail != 0;
}
