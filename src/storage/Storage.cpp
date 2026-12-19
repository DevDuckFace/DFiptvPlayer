#include "storage/Storage.h"
#include "core/Log.h"
#include "core/Util.h"
#include "parser/M3uParser.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace dfiptv::storage {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;
using models::Channel;
using models::ChannelType;
using models::Playlist;

const char* typeToStr(ChannelType t) { return t == ChannelType::Radio ? "radio" : "tv"; }
ChannelType typeFromStr(const std::string& s) { return s == "radio" ? ChannelType::Radio : ChannelType::Tv; }

bool readFile(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// Escrita atômica: grava *.tmp e troca pelo destino (rename substitui no Windows).
bool writeAtomic(const fs::path& path, const std::string& data) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { LOG_E("storage: não foi possível escrever " + tmp.string()); return false; }
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        f.flush();
        if (!f) { LOG_E("storage: falha ao gravar " + tmp.string()); return false; }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        LOG_E("storage: falha ao renomear " + tmp.string() + ": " + ec.message());
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

// Move um JSON corrompido para *.bad, para não perder os dados.
void quarantine(const fs::path& p) {
    std::error_code ec;
    fs::path bad = p;
    bad += ".bad";
    fs::rename(p, bad, ec);
    LOG_W("storage: JSON inválido em " + p.string() + "; movido para " + bad.string());
}

json channelToJson(const Channel& c) {
    return json{{"id", c.id},           {"name", c.name},         {"url", c.url},
                {"logo", c.logo},       {"group", c.group},       {"tvgId", c.tvgId},
                {"type", typeToStr(c.type)}, {"playlistId", c.playlistId},
                {"userAgent", c.userAgent},  {"referrer", c.referrer}};
}

Channel channelFromJson(const json& j) {
    Channel c;
    c.id = j.value("id", std::string());
    c.name = j.value("name", std::string());
    c.url = j.value("url", std::string());
    c.logo = j.value("logo", std::string());
    c.group = j.value("group", std::string());
    c.tvgId = j.value("tvgId", std::string());
    c.type = typeFromStr(j.value("type", std::string("tv")));
    c.playlistId = j.value("playlistId", std::string());
    c.userAgent = j.value("userAgent", std::string());
    c.referrer = j.value("referrer", std::string());
    return c;
}

// Nome de arquivo seguro para o id (ids são hex, mas o JSON pode ter qualquer coisa).
fs::path cachePath(const fs::path& dir, const std::string& id) {
    return dir / "cache" / (util::sanitizeFileName(id) + ".json");
}

std::vector<Channel> readChannelCache(const fs::path& dir, const std::string& id) {
    std::vector<Channel> out;
    std::string text;
    if (!readFile(cachePath(dir, id), text)) return out;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_array()) {
        quarantine(cachePath(dir, id));
        return out;
    }
    for (const auto& item : j) out.push_back(channelFromJson(item));
    return out;
}

} // namespace

std::string dataDir() { return util::appDataDir(); }

// ---------------------------------------------------------------------------
// PlaylistStore
// ---------------------------------------------------------------------------

PlaylistStore::PlaylistStore(std::string dir) : m_dir(dir.empty() ? dataDir() : std::move(dir)) {}

bool PlaylistStore::load() {
    m_playlists.clear();
    const fs::path file = fs::path(m_dir) / "playlists.json";
    std::string text;
    if (!readFile(file, text)) return true; // ausente => vazio

    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("playlists") || !j["playlists"].is_array()) {
        quarantine(file);
        return true;
    }
    for (const auto& item : j["playlists"]) {
        Playlist p;
        p.id = item.value("id", std::string());
        if (p.id.empty()) continue;
        p.name = item.value("name", std::string());
        p.source = item.value("source", std::string());
        p.isUrl = item.value("isUrl", false);
        p.type = typeFromStr(item.value("type", std::string("tv")));
        p.addedAt = item.value("addedAt", int64_t{0});
        p.channels = readChannelCache(m_dir, p.id);
        m_playlists.push_back(std::move(p));
    }
    return true;
}

bool PlaylistStore::save() const {
    json arr = json::array();
    for (const auto& p : m_playlists) {
        arr.push_back({{"id", p.id},
                       {"name", p.name},
                       {"source", p.source},
                       {"isUrl", p.isUrl},
                       {"type", typeToStr(p.type)},
                       {"addedAt", p.addedAt}});
    }
    json root{{"version", 1}, {"playlists", arr}};
    return writeAtomic(fs::path(m_dir) / "playlists.json", root.dump(2));
}

bool PlaylistStore::saveChannelCache(const Playlist& p) const {
    json arr = json::array();
    for (const auto& c : p.channels) arr.push_back(channelToJson(c));
    return writeAtomic(cachePath(m_dir, p.id), arr.dump());
}

Playlist* PlaylistStore::find(const std::string& id) {
    for (auto& p : m_playlists)
        if (p.id == id) return &p;
    return nullptr;
}

std::string PlaylistStore::add(Playlist playlist) {
    if (playlist.id.empty()) playlist.id = util::randomHex(8);
    if (playlist.addedAt == 0) playlist.addedAt = util::unixNow();
    m_playlists.push_back(std::move(playlist));
    const Playlist& added = m_playlists.back();
    saveChannelCache(added);
    save();
    return added.id;
}

bool PlaylistStore::rename(const std::string& id, const std::string& newName) {
    Playlist* p = find(id);
    if (!p || util::trim(newName).empty()) return false;
    p->name = util::trim(newName);
    return save();
}

bool PlaylistStore::remove(const std::string& id) {
    for (auto it = m_playlists.begin(); it != m_playlists.end(); ++it) {
        if (it->id != id) continue;
        m_playlists.erase(it);
        std::error_code ec;
        fs::remove(cachePath(m_dir, id), ec);
        return save();
    }
    return false;
}

bool PlaylistStore::reload(const std::string& id, std::string* error) {
    Playlist* p = find(id);
    if (!p) {
        if (error) *error = "Playlist não encontrada";
        return false;
    }
    parser::ParseResult r = parser::loadPlaylist(p->source, p->id);
    if (!r.ok) {
        if (error) *error = r.error;
        return false;
    }
    return saveChannels(id, r.channels);
}

bool PlaylistStore::saveChannels(const std::string& id, const std::vector<models::Channel>& channels) {
    Playlist* p = find(id);
    if (!p) return false;
    p->channels = channels;
    return saveChannelCache(*p);
}

// ---------------------------------------------------------------------------
// FavoritesStore
// ---------------------------------------------------------------------------

FavoritesStore::FavoritesStore(std::string dir) : m_dir(dir.empty() ? dataDir() : std::move(dir)) {}

bool FavoritesStore::load() {
    m_items.clear();
    const fs::path file = fs::path(m_dir) / "favorites.json";
    std::string text;
    if (!readFile(file, text)) return true;

    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("favorites") || !j["favorites"].is_array()) {
        quarantine(file);
        return true;
    }
    for (const auto& item : j["favorites"]) {
        if (!item.contains("channel") || !item["channel"].is_object()) continue;
        Favorite f;
        f.channel = channelFromJson(item["channel"]);
        f.id = item.value("id", f.channel.id);
        if (f.id.empty()) continue;
        m_items.push_back(std::move(f));
    }
    return true;
}

bool FavoritesStore::save() const {
    json arr = json::array();
    for (const auto& f : m_items) arr.push_back({{"id", f.id}, {"channel", channelToJson(f.channel)}});
    json root{{"version", 1}, {"favorites", arr}};
    return writeAtomic(fs::path(m_dir) / "favorites.json", root.dump(2));
}

std::vector<std::string> FavoritesStore::ids() const {
    std::vector<std::string> out;
    out.reserve(m_items.size());
    for (const auto& f : m_items) out.push_back(f.id);
    return out;
}

bool FavoritesStore::isFavorite(const std::string& channelId) const {
    return find(channelId) != nullptr;
}

const Favorite* FavoritesStore::find(const std::string& channelId) const {
    for (const auto& f : m_items)
        if (f.id == channelId) return &f;
    return nullptr;
}

bool FavoritesStore::toggle(const Channel& channel) {
    if (remove(channel.id)) return false;
    m_items.push_back(Favorite{channel.id, channel});
    save();
    return true;
}

bool FavoritesStore::remove(const std::string& channelId) {
    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        if (it->id != channelId) continue;
        m_items.erase(it);
        save();
        return true;
    }
    return false;
}

} // namespace dfiptv::storage
