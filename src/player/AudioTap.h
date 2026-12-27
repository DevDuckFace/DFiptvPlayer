#pragma once
// CAMADA: PLAYER. Audio decodificado do canal selecionado, antes do volume e do mudo
// (legenda automatica). Ligado por MultiPlayer::setAudioTap(). Os blocos chegam cerca de
// 1,3 s antes de serem ouvidos (o VLC limita a 2 s); logo apos abrir ou engasgar, quase
// sem folga.
#include <chrono>
#include <cstdint>
#include <vector>

namespace dfiptv::player {

struct AudioBlock {
    std::vector<float> mono;             // -1..1, media dos canais de som (~21 ms)
    int                rate    = 0;      // Hz
    int64_t            pts     = 0;      // us, relogio de now(): quando a 1a amostra e ouvida
    unsigned           source  = 0;      // o valor de source() para este canal
    bool               restart = false;  // nao continua o anterior: comeco, reconexao, salto ou perda
};

// Um so por processo, como o plugin do VLC, e vive ate o fim dele. O que esta aqui pode
// ser chamado de qualquer thread, mas read() de uma so.
class AudioTap {
public:
    static AudioTap& instance();

    // Junta a `out` o que chegou, esperando ate `wait` se nao ha nada; false = nada. A fila
    // guarda 10 s: quem atrasa mais perde o mais antigo.
    bool read(std::vector<AudioBlock>& out, std::chrono::milliseconds wait);

    static int64_t now();        // us; o bloco comeca a ser ouvido quando now() >= pts
    // Canal ouvido: 0 = nenhum ou desligado. Ja e o novo quando select(), open() ou close()
    // do MultiPlayer retorna, e nunca se repete. read() so entrega blocos da fonte atual.
    unsigned source() const;
    bool     available() const;  // false: falta o plugin

    // --- so a camada de player ---
    void attach(void* player);         // libvlc_media_player_t, antes de tocar
    void changeSource(bool any);       // outro canal, ou nenhum
    void listen(const void* player);   // de quem vem o audio da fonte atual; repetir nao faz nada

private:
    AudioTap();
    struct State;
    State& m;   // nunca destruido: a thread de som pode chegar enquanto o processo termina
};

} // namespace dfiptv::player
