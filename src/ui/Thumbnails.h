#pragma once
// CAMADA: UI. Miniaturas dos cards: fachada sobre player::ThumbnailService
// (fila + captura ao vivo em %TEMP%\DFiptvPlayer\thumbs). A UI só chama
// request() para os cards visíveis e lê o estado a cada quadro; nada bloqueia.

#include "models/Channel.h"
#include "player/ThumbnailService.h"
#include "ui/TextureCache.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace dfiptv::ui {

enum class ThumbState { None, Pending, Running, Ready, Failed };

struct ThumbInfo {
    ThumbState  state = ThumbState::None;
    std::string path;     // jpg quando state == Ready
};

class Thumbnails {
public:

    static Thumbnails& get() {
        static Thumbnails instance;
        return instance;
    }

    // Enfileira o canal (se preciso) e devolve o estado atual.
    ThumbInfo request(const models::Channel& channel, bool low = false) {
        using S = player::ThumbnailService::State;
        m_svc.request(channel, low ? player::ThumbnailService::Priority::Low : player::ThumbnailService::Priority::High);
        ThumbInfo info;
        switch (m_svc.state(channel.id)) {
            case S::Pending:
            case S::Running:
                info.state = m_svc.state(channel.id) == S::Running ? ThumbState::Running : ThumbState::Pending;
                break;
            case S::Done: {
                const std::string p = m_svc.path(channel.id);
                if (!p.empty()) reloadIfChanged(channel.id, p);
                if (!p.empty()) { info.state = ThumbState::Ready; info.path = p; }
                else            { info.state = ThumbState::Pending; }
                break;
            }
            case S::Failed:  info.state = ThumbState::Failed; break;
            case S::NoVideo: info.state = ThumbState::None;   break;   // rádio: usa logo/ícone
        }
        return info;
    }

    // Cancela a captura de um canal (card que saiu da tela).
    void cancel(const std::string& channelId) { m_svc.cancel(channelId); }

    // "Atualizar miniaturas": recaptura; a imagem antiga fica até a nova chegar.
    void refresh(const std::vector<models::Channel>& channels) { m_svc.refresh(channels); }
    // Ao entrar no Player: solta a rede para os vídeos.
    void cancelAll() { m_svc.cancelAll(); }

    // Config: cancela a fila e apaga os jpg do cache.
    void clearCache() { m_svc.clearCache(); }

    // Config: limite de capturas simultâneas.
    // 0 = automático (o serviço decide); senão, 1..32.
    void setMaxConcurrent(int n) { m_svc.setConcurrency(n); }
    int  concurrency() const { return m_svc.concurrency(); }
    // Quantos canais estão tocando: no automático, as capturas cedem a vez.
    void setPlaybackLoad(int streams) { m_svc.setPlaybackLoad(streams); }

private:
    Thumbnails() = default;

    // O jpg novo tem o mesmo caminho do antigo: só a versão mostra que mudou.
    void reloadIfChanged(const std::string& id, const std::string& path) {
        const unsigned version = m_svc.version(id);
        const auto [it, added] = m_versions.try_emplace(id, version);
        if (added || it->second == version) return;
        it->second = version;
        TextureCache::get().invalidate(path);
    }

    player::ThumbnailService m_svc;
    std::unordered_map<std::string, unsigned> m_versions;
};

} // namespace dfiptv::ui
