// Contrato da SubtitleService, conferido na versão de mentira.
#include "FakeSubtitleService.h"
#include "subtitles/ModelFile.h"
#include "subtitles/Language.h"
#include "subtitles/Pages.h"
#include "subtitles/PackItems.h"   // os dois cabeçalhos precisam conviver
#include "subtitles/Protocol.h"

#include <cstdio>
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
    const auto chat = GgufMaker().text("general.architecture", "llama").text("general.name", "Meu").text("tokenizer.chat_template", "{{x}}")
                          .list("tokenizer.ggml.tokens", {"a", "b"}).list("general.languages", {"en", "Portuguese"});
    auto m = read(chat.make());
    CHECK(m.unfit(ModelKind::Translate).empty() && m.name == "Meu" && m.bytes == fs::file_size(file));
    CHECK(m.languageWarning("pt").empty() && m.languageWarning("ru") == "subtitles.model.warn_language");
    CHECK(m.unfit(ModelKind::Speech) == "subtitles.model.not_speech");
    CHECK(read(GgufMaker(chat).num("split.count", 3).make()).unfit(ModelKind::Translate) == "subtitles.model.split");
    CHECK(read(GgufMaker().text("general.architecture", "llama").make()).unfit(ModelKind::Translate) == "subtitles.model.no_chat");
    CHECK(read(GgufMaker().text("general.architecture", "llama").text("tokenizer.chat_template", "x").make()).languageWarning("pt") == "subtitles.model.warn_unknown");
    CHECK(read(GgufMaker().text("general.architecture", "plamo3").text("tokenizer.chat_template", "x").make()).languageWarning("pt") == "subtitles.model.warn_language");

    const auto speech = GgufMaker().text("general.architecture", "asr").text("asr.head_type", "rnnt").num("asr.encoder.cache_supported", 1);
    CHECK(read(speech.make()).unfit(ModelKind::Speech).empty() && read(speech.make()).languages == std::vector<std::string>{"en"});
    CHECK(read(speech.make()).unfit(ModelKind::Translate) == "subtitles.model.is_speech");
    CHECK(read(GgufMaker(speech).list("asr.rnnt.prompt_dictionary", {"pt-BR:12", "en:0"}).make()).languageWarning("pt").empty());
    CHECK(read(GgufMaker().text("general.architecture", "asr").text("asr.head_type", "tdt").num("asr.encoder.cache_supported", 1).make()).unfit(ModelKind::Speech) == "subtitles.model.not_live");
    CHECK(read(GgufMaker().text("general.architecture", "asr").text("asr.head_type", "rnnt").make()).unfit(ModelKind::Speech) == "subtitles.model.not_live");

    // Cortado em qualquer ponto antes dos pesos, ou com lixo no meio: recusa, sem cair.
    const std::string good = chat.make();
    for (size_t n = 0; n + 600 <= good.size(); n += 3) CHECK(!read(good.substr(0, n)).unfit(ModelKind::Translate).empty());
    for (size_t at = 4; at < good.size() - 600; at += 5) {
        std::string bad = good;
        for (size_t k = 0; k < 4; ++k) bad[at + k] = '\xFF';
        read(bad);
    }
    CHECK(read("<html>nao e modelo</html>").unfit(ModelKind::Translate) == "subtitles.model.not_gguf");
    CHECK(ModelFile::read(dir).unfit(ModelKind::Translate) == "subtitles.model.unreadable");
    CHECK(ModelFile::read(dir / L"nada.gguf").unfit(ModelKind::Translate) == "subtitles.model.unreadable");
    fs::remove_all(dir);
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
        s.chooseModel(ModelKind::Translate, "D:\\Modelos\\warn_slow.gguf");
        t += o.testMs;
        CHECK(model().test == Test::Accepted && model().chosen == "D:\\Modelos\\warn_slow.gguf" && model().warningKeys.size() == 1);
        s.chooseModel(ModelKind::Translate, "D:/outro.gguf");
        s.cancelTask();
        CHECK(!s.busy() && model().test == Test::None && !model().chosen.empty());   // cancelar mantém o que valia
        s.chooseModel(ModelKind::Translate, "");
        CHECK(model().chosen.empty() && model().warningKeys.empty() && !s.busy());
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

int main() {
    testPhrases();
    testModelsAndUpdate();
    testModelFile();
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
