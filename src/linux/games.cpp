#include "linux/games.h"

#include "linux/platform.h"
#include "ombra/json.h"
#include "ombra/util.h"

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace ombra::lin {
namespace {

// The quoted values of `key` in one of Steam's text files.
std::vector<std::string> SteamValues(const std::string& text, const std::string& key) {
    std::vector<std::string> out;
    std::istringstream       in(text);
    for (std::string line; std::getline(in, line);) {
        std::vector<std::string> words;
        for (size_t at = 0; (at = line.find('"', at)) != std::string::npos;) {
            const size_t end = line.find('"', at + 1);
            if (end == std::string::npos) break;
            words.push_back(line.substr(at + 1, end - at - 1));
            at = end + 1;
        }
        if (words.size() == 2 && words[0] == key) out.push_back(words[1]);
    }
    return out;
}

GameEntry Entry(const std::string& name, const std::string& path, GameSource source, const std::string& icon = {}) {
    GameEntry g;
    g.name     = WideFromUtf8(name);
    g.path     = WideFromUtf8(path);
    g.source   = source;
    g.detected = true;
    g.icon     = WideFromUtf8(icon);
    return g;
}

void Steam(std::vector<GameEntry>& out) {
    for (const char* root : {"~/.local/share/Steam", "~/.var/app/com.valvesoftware.Steam/.local/share/Steam"}) {
        const std::string steam = ExpandHome(root);
        for (const std::string& library : SteamValues(ReadTextFile(steam + "/steamapps/libraryfolders.vdf"), "path")) {
            std::error_code ec;
            for (const auto& file : fs::directory_iterator(library + "/steamapps", ec)) {
                if (file.path().extension() != ".acf") continue;
                const std::string text = ReadTextFile(file.path().string());
                const auto names = SteamValues(text, "name"), folders = SteamValues(text, "installdir"), ids = SteamValues(text, "appid");
                if (names.empty() || folders.empty() || ids.empty()) continue;
                const std::string& name = names[0];
                // What Steam installs for games, not games.
                if (name.rfind("Proton", 0) == 0 || name.rfind("Steam Linux Runtime", 0) == 0 || name.rfind("Steamworks", 0) == 0) continue;
                std::string icon;
                for (const auto& picture : fs::directory_iterator(steam + "/appcache/librarycache/" + ids[0], ec)) {
                    const std::string file_name = picture.path().filename().string();
                    if (picture.path().extension() == ".jpg" && file_name.size() == 44) icon = picture.path().string();  // named by its hash
                }
                out.push_back(Entry(name, library + "/steamapps/common/" + folders[0], GameSource::Steam, icon));
            }
        }
    }
}

std::string Str(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::String ? f->str : std::string();
}

void Heroic(std::vector<GameEntry>& out) {
    for (const char* root : {"~/.config/heroic", "~/.var/app/com.heroicgameslauncher.hgl/config/heroic", "~/.config"}) {
        const std::string base = ExpandHome(root);
        const auto read = [&](const std::string& file) {
            try {
                if (const std::string text = ReadTextFile(base + file); !text.empty()) return ParseJson(text);
            } catch (const std::string&) {
            }
            return JsonValue{};
        };
        for (const char* file : {"/legendaryConfig/legendary/installed.json", "/legendary/installed.json"})
            for (const auto& [id, game] : read(file).obj)
                if (const std::string path = Str(game, "install_path"); !path.empty()) out.push_back(Entry(Str(game, "title"), path, GameSource::Epic));
        const JsonValue gog = read("/gog_store/installed.json");
        if (const JsonValue* list = gog.Find("installed"))
            for (const JsonValue& game : list->arr)
                if (const std::string path = Str(game, "install_path"); !path.empty())
                    out.push_back(Entry(fs::path(path).filename().string(), path, GameSource::Gog));
    }
}

}  // namespace

void Games::Rescan() {
    std::vector<GameEntry> found;
    Steam(found);
    Heroic(found);
    std::vector<GameEntry> once;
    for (GameEntry& g : found)
        if (std::none_of(once.begin(), once.end(), [&](const GameEntry& o) { return GameKey(o.path) == GameKey(g.path); })) once.push_back(std::move(g));
    std::lock_guard<std::mutex> lock(mutex_);
    detected_ = std::move(once);
    merged_   = MergeGames(detected_, decisions_);
}

void Games::SetDecisions(std::vector<GameEntry> decisions) {
    std::lock_guard<std::mutex> lock(mutex_);
    decisions_ = std::move(decisions);
    merged_    = MergeGames(detected_, decisions_);
}

std::vector<GameEntry> Games::List() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return merged_;
}

std::string Games::NameOf(const Window& window, GameVerdict* verdict) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const GameEntry*  match = nullptr;
    const std::string program = window.Program();
    const GameVerdict v = program.empty() ? GameVerdict::Unknown : ClassifyImage(merged_, WideFromUtf8(program), &match);
    if (verdict) *verdict = v;
    if (v == GameVerdict::NotGame) return {};
    if (v == GameVerdict::Game && match && !match->name.empty()) return NarrowUtf8(match->name);
    return window.GuessGame();
}

}  // namespace ombra::lin
