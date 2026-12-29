#pragma once
// O teste curto de um modelo que a pessoa escolheu, ou de uma versão nova do llama.cpp, antes de
// passar a usar. Cada um devolve uma chave de kModelReasons, um aviso de kModelWarnings, ou "".

#include "../Language.h"
#include "Resampler.h"
#include "Speech.h"
#include "TinySpeech.h"
#include "Translator.h"

#include <sapi.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "sapi.lib")

namespace dfiptv::subtitles {

inline std::string tryTranslation(Translator& translator, const std::string& target) {
    static const std::vector<std::string> english = {
        "Good evening, and thank you for watching the news with us tonight.",
        "The government announced this morning that the new train line will open next week.",
        "Heavy rain is expected in the north of the country, and schools will be closed tomorrow."};
    static const std::vector<std::string> spanish = {
        "Buenas noches y gracias por ver las noticias con nosotros esta noche.",
        "El gobierno anunció esta mañana que la nueva línea de tren abrirá la próxima semana.",
        "Se esperan lluvias fuertes en el norte del país y las escuelas estarán cerradas mañana."};
    const std::string from = target == "en" ? "es" : "en";
    std::string all;
    int slowest = 0, answered = 0;
    for (const auto& phrase : from == "en" ? english : spanish) {
        translator.translate(phrase, target, "", [] { return false; });   // a primeira vez prepara a placa
        const auto began = std::chrono::steady_clock::now();
        const std::string out = translator.translate(phrase + " ", target, "", [&] { return std::chrono::steady_clock::now() - began > std::chrono::seconds(15); });
        slowest = std::max(slowest, int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()));
        if (out.empty() || out == phrase || columnsOf(out) > 40 + 3 * columnsOf(phrase)) continue;
        ++answered;
        all += out + " ";
    }
    if (slowest > 3000) return "subtitles.model.too_slow";
    if (answered < 2) return "subtitles.model.no_answer";
    const std::string language = guessLanguage(all);
    if (!language.empty() && language != target) return "subtitles.model.wrong_language";
    return slowest > 1000 ? "subtitles.model.warn_slow" : "";
}

template <class T> void release(T*& p) { if (p) p->Release(); p = nullptr; }

// Uma frase dita pela voz do próprio Windows, em 16 kHz, só na memória. Vazio = sem voz instalada.
inline std::vector<float> windowsVoice(std::string* language = nullptr) {
    std::vector<float> out;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return out;
    {
        ISpVoice* voice = nullptr;
        ISpStream* stream = nullptr;
        IStream* memory = nullptr;
        ISpObjectToken* token = nullptr;
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
        if (SUCCEEDED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void**>(&voice)))
            && SUCCEEDED(CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_ALL, IID_ISpStream, reinterpret_cast<void**>(&stream)))
            && SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &memory))
            && SUCCEEDED(stream->SetBaseStream(memory, SPDFID_WaveFormatEx, &format))
            && SUCCEEDED(voice->SetOutput(stream, FALSE))) {
            const char* spoken = "en";
            const wchar_t* text = L"Good evening. The new train line opens next week, and it will take people to the city center.";
            if (SUCCEEDED(voice->GetVoice(&token)) && token) {
                ISpDataKey* attributes = nullptr;
                LPWSTR id = nullptr;
                if (SUCCEEDED(token->OpenKey(L"Attributes", &attributes)) && SUCCEEDED(attributes->GetStringValue(L"Language", &id))) {
                    switch (PRIMARYLANGID(wcstoul(id, nullptr, 16))) {
                    case LANG_PORTUGUESE: spoken = "pt"; text = L"Boa noite. A nova linha de trem abre na próxima semana e vai levar as pessoas ao centro da cidade."; break;
                    case LANG_SPANISH: spoken = "es"; text = L"Buenas noches. La nueva línea de tren abre la próxima semana y llevará a la gente al centro de la ciudad."; break;
                    case LANG_FRENCH: spoken = "fr"; text = L"Bonsoir. La nouvelle ligne de train ouvre la semaine prochaine et amènera les gens au centre de la ville."; break;
                    case LANG_GERMAN: spoken = "de"; text = L"Guten Abend. Die neue Bahnlinie wird nächste Woche eröffnet und bringt die Menschen in die Innenstadt."; break;
                    case LANG_ITALIAN: spoken = "it"; text = L"Buonasera. La nuova linea ferroviaria apre la prossima settimana e porterà le persone al centro della città."; break;
                    case LANG_TURKISH: spoken = "tr"; text = L"İyi akşamlar. Yeni tren hattı gelecek hafta açılıyor ve insanları şehir merkezine götürecek."; break;
                    case LANG_RUSSIAN: spoken = "ru"; text = L"Добрый вечер. Новая линия поезда откроется на следующей неделе и доставит людей в центр города."; break;
                    case LANG_CHINESE: spoken = "zh"; text = L"晚上好。新的火车线路下周开通，会把人们送到市中心。"; break;
                    default: break;
                    }
                }
                CoTaskMemFree(id);
                release(attributes);
            }
            HGLOBAL data = nullptr;
            if (language) *language = spoken;
            if (SUCCEEDED(voice->Speak(text, SPF_DEFAULT | SPF_IS_NOT_XML, nullptr)) && SUCCEEDED(GetHGlobalFromStream(memory, &data))) {
                STATSTG size{};
                memory->Stat(&size, STATFLAG_NONAME);
                if (const auto* pcm = static_cast<const short*>(GlobalLock(data))) {
                    for (size_t i = 0; i < size_t(size.cbSize.QuadPart / 2); ++i) out.push_back(float(pcm[i]) / 32768.f);
                    GlobalUnlock(data);
                }
            }
        }
        release(token);
        release(voice);
        release(stream);
        release(memory);
    }
    CoUninitialize();
    return out;
}

// O TinyASR acabou de ser baixado: abre o pacote e ouve alguns segundos. A voz do Windows só serve de
// prova se for do idioma do pacote; senão, basta ele dar conta do som.
inline std::string tryTiny(TinySpeech& speech, const std::string& language) {
    std::string spoken;
    auto audio = windowsVoice(&spoken);
    const bool counts = audio.size() > size_t(Resampler::kRate) && language.substr(0, language.find('-')) == spoken;
    audio.resize(audio.size() + size_t(4 * Resampler::kRate));
    speech.open("");
    speech.push(audio.data(), audio.size());
    std::string text, current;
    for (int i = 0; i < 1500 && (i < 10 || speech.behindMs() >= 160); ++i, Sleep(20))
        for (Heard h; speech.next(h);) {
            current = h.text;
            if (h.final) { text += current + " "; current.clear(); }
        }
    if (speech.behindMs() >= 160 || (counts && columnsOf(text + current) < 10)) return "subtitles.model.no_answer";
    return "";
}

inline std::string trySpeech(Ear& speech) {
    auto audio = windowsVoice();
    const bool spoke = audio.size() > size_t(Resampler::kRate);
    audio.resize(audio.size() + size_t(3 * Resampler::kRate));   // a pausa final fecha a frase
    speech.open("auto");
    std::string text, current;
    const auto began = std::chrono::steady_clock::now();
    for (size_t at = 0; at < audio.size(); at += 5120) {
        speech.push(audio.data() + at, std::min<size_t>(5120, audio.size() - at));
        for (Heard h; speech.next(h);) {
            current = h.text;
            if (h.final) { text += current + " "; current.clear(); }
        }
    }
    text += current;
    speech.close();
    const double took = speech.share(std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() * Resampler::kRate / double(audio.size()));
    if (took > .8) return "subtitles.model.too_slow";   // 1 = leva para ouvir o mesmo tempo que a fala
    if (spoke && columnsOf(text) < 10) return "subtitles.model.no_answer";   // sem voz no Windows, basta ter aberto e ouvido o silêncio
    return took > .4 ? "subtitles.model.warn_slow" : "";
}

} // namespace dfiptv::subtitles
