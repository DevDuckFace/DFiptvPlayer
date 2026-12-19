#pragma once
// CAMADA: UI. Miniaturas dos cards: fachada sobre player::ThumbnailService
// (fila + captura ao vivo em %TEMP%\DFiptvPlayer\thumbs). A UI só chama
// request() para os cards visíveis e lê o estado a cada quadro; nada bloqueia.

#include "core/Util.h"
#include "models/Channel.h"
#include "player/ThumbnailService.h"

#include <filesystem>
#include <string>
#include <system_error>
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

    // "Atualizar miniaturas": apaga e recaptura os canais informados.
    void refresh(const std::vector<models::Channel>& channels) { m_svc.refresh(channels); }

    // Config: cancela a fila e apaga os jpg do cache.
    void clearCache() {
        m_svc.cancelAll();
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(util::widen(m_svc.dir()), ec)) {
            if (entry.path().extension() == L".jpg") std::filesystem::remove(entry.path(), ec);
        }
    }

    // Config: limite de capturas simultâneas (1..4).
    void setMaxConcurrent(int n) { m_svc.setConcurrency(n); }

private:
    Thumbnails() = default;
    player::ThumbnailService m_svc;
};

} // namespace dfiptv::ui
