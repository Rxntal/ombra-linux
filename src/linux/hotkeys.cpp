#include "linux/hotkeys.h"

#include "linux/desktop.h"
#include "ombra/json.h"
#include "ombra/log.h"

#include <algorithm>
#include <climits>
#include <unistd.h>

namespace ombra::lin {
namespace {

// The program beside this one, else by name.
std::string Beside(const std::string& name) {
    char          self[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof(self));
    if (n <= 0) return name;
    const std::string path = std::string(self, static_cast<size_t>(n));
    const std::string full = path.substr(0, path.rfind('/') + 1) + name;
    if (::access(full.c_str(), X_OK) != 0) return name;
    return full.find_first_of(" '\"\\$") == std::string::npos ? full : "'" + full + "'";
}

struct Keys {
    int         mods = 0;  // Hyprland's mask
    std::string key;
};
Keys Split(const std::string& spec) {
    Keys k;
    for (size_t at = 0; at <= spec.size();) {
        const size_t      plus = std::min(spec.find('+', at), spec.size());
        const std::string word = spec.substr(at, plus - at);
        at = plus + 1;
        if (word == "Shift") k.mods |= 1;
        else if (word == "Ctrl") k.mods |= 4;
        else if (word == "Alt") k.mods |= 8;
        else if (word == "Win") k.mods |= 64;
        else k.key = word;
    }
    static const std::pair<const char*, const char*> kNames[] = {
        {"PageUp", "Prior"}, {"PageDown", "Next"}, {"Enter", "Return"}, {"Esc", "Escape"}, {"Space", "space"}, {"PrintScreen", "Print"},
        {"Backspace", "BackSpace"}, {"ScrollLock", "Scroll_Lock"}};
    for (const auto& [ours, theirs] : kNames)
        if (k.key == ours) k.key = theirs;
    if (k.key.size() == 4 && k.key.rfind("Num", 0) == 0) k.key = "KP_" + k.key.substr(3);
    return k;
}

bool Same(const std::string& a, const std::string& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

bool Bound(const std::string& spec) {
    const Keys k = Split(spec);
    try {
        const JsonValue all = ParseJson(AskHyprland("j/binds"));
        for (const JsonValue& b : all.arr) {
            const JsonValue *mods = b.Find("modmask"), *key = b.Find("key"), *map = b.Find("submap");
            if (mods && key && static_cast<int>(mods->num) == k.mods && Same(key->str, k.key) && (!map || map->str.empty())) return true;
        }
    } catch (const std::string&) {
    }
    return false;
}

std::string Quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) out += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
    return out + "\"";
}

// Settings in Lua take Lua, older ones a keyword.
bool Tell(const std::string& lua, const std::string& keyword) {
    return AskHyprland("eval " + lua).rfind("ok", 0) == 0 || AskHyprland("keyword " + keyword).rfind("ok", 0) == 0;
}

}  // namespace

std::string HyprlandKeys(const std::string& spec) {
    const Keys  k = Split(spec);
    std::string out;
    for (const auto& [bit, name] : {std::pair{64, "SUPER"}, {4, "CTRL"}, {8, "ALT"}, {1, "SHIFT"}})
        if (k.mods & bit) out += std::string(name) + " + ";
    return out + k.key;
}

Hotkeys::~Hotkeys() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Binding& b : bindings_) Unbind(b);
}

void Hotkeys::Bind(Binding& b) {
    if (b.spec.empty()) {
        b.ok = true;
        return;
    }
    // Already the desktop's (its settings file binds it, perhaps to Ombra): left as it is.
    if (Bound(b.spec)) {
        b.ok = true;
        return;
    }
    const Keys  k = Split(b.spec);
    std::string mods;
    for (const auto& [bit, name] : {std::pair{64, "SUPER"}, {4, "CTRL"}, {8, "ALT"}, {1, "SHIFT"}})
        if (k.mods & bit) mods += std::string(mods.empty() ? "" : "_") + name;
    Tell("hl.bind(" + Quoted(HyprlandKeys(b.spec)) + ", hl.dsp.exec_cmd(" + Quoted(b.command) + "))",
         "bind " + mods + "," + k.key + ",exec," + b.command);
    b.ok = b.ours = Bound(b.spec);
    if (!b.ok) Log::Warn("hotkeys: this desktop didn't take %s", b.spec.c_str());
}

void Hotkeys::Unbind(Binding& b) {
    if (!b.ours) return;
    const Keys k = Split(b.spec);
    std::string mods;
    for (const auto& [bit, name] : {std::pair{64, "SUPER"}, {4, "CTRL"}, {8, "ALT"}, {1, "SHIFT"}})
        if (k.mods & bit) mods += std::string(mods.empty() ? "" : "_") + name;
    Tell("hl.unbind(" + Quoted(HyprlandKeys(b.spec)) + ")", "unbind " + mods + "," + k.key);
    b.ours = b.ok = false;
}

void Hotkeys::Apply(const Config& c) {
    const std::string ombra = Beside("ombra"), ui = Beside("ombra-ui");
    std::vector<Binding> wanted = {
        {"hotkeys.save_replay", c.hotkeys_save_replay, ombra + " clip --no-wait"},
        {"hotkeys.toggle_buffer", c.hotkeys_toggle_buffer, ombra + " replay toggle"},
        {"hotkeys.toggle_record", c.hotkeys_toggle_record, ombra + " record toggle" + (c.record_start_back ? " --before 30" : "")},
        {"hotkeys.bookmark", c.hotkeys_bookmark, ombra + " marker"},
        {"hotkeys.screenshot", c.hotkeys_screenshot, ombra + " screenshot"},
        {"hotkeys.overlay", c.hotkeys_overlay, ui + " --toggle"},
    };
    std::lock_guard<std::mutex> lock(mutex_);
    for (Binding& w : wanted)
        for (const Binding& b : bindings_)
            if (b.key == w.key && b.spec == w.spec && b.command == w.command) w = b;
    for (Binding& b : bindings_)
        if (std::none_of(wanted.begin(), wanted.end(), [&](const Binding& w) { return w.key == b.key && w.spec == b.spec && w.command == b.command; }))
            Unbind(b);
    bindings_ = std::move(wanted);
    if (!suspended_)
        for (Binding& b : bindings_)
            if (!b.ok) Bind(b);
}

void Hotkeys::Suspend(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (suspended_ == on) return;
    suspended_ = on;
    for (Binding& b : bindings_) on ? Unbind(b) : b.ok ? void() : Bind(b);
}

void Hotkeys::Check() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (suspended_) return;
    for (Binding& b : bindings_)
        if (b.ours && !Bound(b.spec)) Bind(b);
}

std::vector<Binding> Hotkeys::Bindings() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bindings_;
}
bool Hotkeys::Suspended() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return suspended_;
}

}  // namespace ombra::lin
