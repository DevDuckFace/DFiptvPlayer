#pragma once
// Mensagens entre o app e o processo auxiliar da legenda, por dois canos anônimos herdados só
// por ele: nenhum outro programa consegue abri-los, e não há porta de rede.
// Os dois lados saem do mesmo código; kProtocol confere que são da mesma versão.

#include "Timeline.h"

#include <windows.h>

#include <cstring>
#include <type_traits>

namespace dfiptv::subtitles {

inline constexpr uint32_t kProtocol = 9;

enum class Msg : uint32_t {
    Audio = 1,    // app: fonte, pts, taxa, recomeço, amostras
    Target,       // app: idioma de destino
    Sound,        // app: volume (%) e corte do fundo do som que vai ao modelo; antes do primeiro áudio e a cada mudança
    Ready = 10,   // auxiliar: kProtocol, e se quem ouve transcreve trechos
    Fail,         // auxiliar: chave de erro, detalhe técnico para o log (nunca fala nem texto)
    Phrase,       // auxiliar: PhraseUpdate
    Alive,        // auxiliar, a cada segundo: ms de áudio e número de frases descartados até agora
    Language,     // auxiliar, com o TinyASR em "auto": fonte, idioma ouvido, e ele de novo se falta o pacote
    Tested,       // auxiliar aberto só para teste: "" ou a chave do motivo; depois, sai
    Mode,         // auxiliar, ao abrir: algum modelo não coube na placa (será lento)?, e um texto para o log
};

class Packer {
public:
    explicit Packer(Msg type) { put(uint32_t(type)); put(uint32_t(0)); }
    template <class T> Packer& put(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        return raw(&v, sizeof v);
    }
    Packer& put(const std::string& s) { put(uint32_t(s.size())); return raw(s.data(), s.size()); }
    template <class T> Packer& put(const std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        put(uint32_t(v.size()));
        return raw(v.data(), v.size() * sizeof(T));
    }
    bool send(HANDLE pipe) {
        const uint32_t size = uint32_t(m_data.size() - 8);
        std::memcpy(m_data.data() + 4, &size, 4);
        for (size_t at = 0; at < m_data.size();) {
            DWORD n = 0;
            if (!WriteFile(pipe, m_data.data() + at, DWORD(m_data.size() - at), &n, nullptr) || !n) return false;
            at += n;
        }
        return true;
    }

private:
    Packer& raw(const void* p, size_t n) {
        const auto* b = static_cast<const char*>(p);
        m_data.insert(m_data.end(), b, b + n);
        return *this;
    }
    std::vector<char> m_data;
};

struct Message {
    Msg               type{};
    std::vector<char> data;
    size_t            at = 0;
    bool              ok = true;   // false: tentou ler além do fim

    template <class T> T get() {
        T v{};
        if (data.size() - at < sizeof v) { ok = false; at = data.size(); return v; }
        std::memcpy(&v, data.data() + at, sizeof v);
        at += sizeof v;
        return v;
    }
    std::string text() {
        const size_t n = count(1);
        std::string s(data.data() + at, n);
        at += n;
        return s;
    }
    template <class T> std::vector<T> list() {
        std::vector<T> v(count(sizeof(T)));
        if (!v.empty()) std::memcpy(v.data(), data.data() + at, v.size() * sizeof(T));
        at += v.size() * sizeof(T);
        return v;
    }

    static bool read(HANDLE pipe, Message& m) {
        uint32_t head[2]{};
        if (!readAll(pipe, head, sizeof head) || head[1] > (64u << 20)) return false;
        m = {};
        m.type = Msg(head[0]);
        m.data.resize(head[1]);
        return readAll(pipe, m.data.data(), m.data.size());
    }

private:
    size_t count(size_t each) {
        const size_t n = get<uint32_t>();
        if (n <= (data.size() - at) / each) return n;
        ok = false;
        return 0;
    }
    static bool readAll(HANDLE pipe, void* to, size_t size) {
        for (size_t at = 0; at < size;) {
            DWORD n = 0;
            if (!ReadFile(pipe, static_cast<char*>(to) + at, DWORD(size - at), &n, nullptr) || !n) return false;
            at += n;
        }
        return true;
    }
};

inline Packer pack(const PhraseUpdate& u) {
    Packer p(Msg::Phrase);
    p.put(u.source).put(u.phrase).put(u.final).put(u.translated).put(u.stable).put(u.language).put(u.target).put(u.text).put(u.marks);
    return p;
}
inline PhraseUpdate unpackPhrase(Message& m) {
    PhraseUpdate u;
    u.source = m.get<unsigned>();
    u.phrase = m.get<uint64_t>();
    u.final = m.get<bool>();
    u.translated = m.get<bool>();
    u.stable = m.get<uint32_t>();
    u.language = m.text();
    u.target = m.text();
    u.text = m.text();
    u.marks = m.list<PhraseUpdate::Mark>();
    return u;
}

} // namespace dfiptv::subtitles
