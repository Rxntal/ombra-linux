#include "linux/desktop.h"

#include "ombra/json.h"

#include <gio/gio.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace ombra::lin {
namespace {

int Connect(const std::string& path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof(a.sun_path)) return -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    const timeval limit{0, 300000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0) return fd;
    ::close(fd);
    return -1;
}

bool ReadAll(int fd, void* out, size_t size) {
    for (auto* p = static_cast<char*>(out); size > 0;) {
        const ssize_t n = ::read(fd, p, size);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

std::string AskHyprland(const std::string& request) {
    const char* run = std::getenv("XDG_RUNTIME_DIR");
    const char* id  = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!run || !id) return {};
    const int fd = Connect(std::string(run) + "/hypr/" + id + "/.socket.sock");
    if (fd < 0) return {};
    std::string out;
    if (::write(fd, request.data(), request.size()) == static_cast<ssize_t>(request.size())) {
        std::array<char, 4096> chunk;
        for (ssize_t n; (n = ::read(fd, chunk.data(), chunk.size())) > 0;) out.append(chunk.data(), static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

namespace {

std::string AskSway() {
    const char* path = std::getenv("SWAYSOCK");
    if (!path) return {};
    const int fd = Connect(path);
    if (fd < 0) return {};
    char           head[14] = {'i', '3', '-', 'i', 'p', 'c'};
    const uint32_t get_tree = 4;
    std::memcpy(head + 10, &get_tree, 4);
    std::string out;
    uint32_t    size = 0;
    if (::write(fd, head, sizeof(head)) == sizeof(head) && ReadAll(fd, head, sizeof(head))) {
        std::memcpy(&size, head + 6, 4);
        if (size < (16u << 20)) out.resize(size);
        if (!ReadAll(fd, out.data(), out.size())) out.clear();
    }
    ::close(fd);
    return out;
}

std::string Str(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::String ? f->str : std::string();
}
double Num(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Number ? f->num : 0;
}

bool EndsWith(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

// `app` is the window's class or app id.
std::string GameName(const std::string& app, const std::string& title, bool fullscreen) {
    std::string lower = app;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    const bool steam = lower.rfind("steam_app_", 0) == 0;
    const bool wine  = EndsWith(lower, ".exe");
    // Fullscreen, but not games.
    for (const char* other : {"firefox", "chrom", "brave", "zen", "vivaldi", "mpv", "vlc", "kitty", "alacritty", "foot",
                              "ghostty", "code", "discord", "spotify", "obsidian", "ombra", "totem", "nautilus", "dolphin"})
        if (!steam && !wine && lower.find(other) != std::string::npos) return {};
    if (!steam && !wine && !fullscreen) return {};
    // Steam's class is only a number; its window's title is the game's name.
    if (steam) return title.empty() ? app : title;
    if (wine) return app.substr(0, app.size() - 4);
    return app.empty() ? title : app;
}

void InTree(const JsonValue& node, std::vector<Window>& out) {
    if (Num(node, "pid") > 0) {
        Window w;
        w.id    = static_cast<uint64_t>(Num(node, "id"));
        w.app   = Str(node, "app_id");
        const JsonValue* x11 = node.Find("window_properties");
        if (w.app.empty() && x11) w.app = Str(*x11, "class");
        w.title = Str(node, "name");
        w.pid   = static_cast<int>(Num(node, "pid"));
        if (const JsonValue* r = node.Find("rect")) {
            w.x = static_cast<int>(Num(*r, "x"));
            w.y = static_cast<int>(Num(*r, "y"));
            w.width = static_cast<int>(Num(*r, "width"));
            w.height = static_cast<int>(Num(*r, "height"));
        }
        const JsonValue* focused = node.Find("focused");
        w.focused    = focused && focused->b;
        w.fullscreen = Num(node, "fullscreen_mode") > 0;
        out.push_back(std::move(w));
    }
    for (const char* list : {"nodes", "floating_nodes"})
        if (const JsonValue* children = node.Find(list))
            for (const JsonValue& child : children->arr) InTree(child, out);
}

// 1 is only maximized. A number, a bool in old versions.
bool Fullscreen(const JsonValue& w) {
    const JsonValue* f = w.Find("fullscreen");
    return f && (f->type == JsonValue::Type::Bool ? f->b : f->num >= 2);
}

}  // namespace

std::string GameFromHyprland(const std::string& json) {
    try {
        const JsonValue w = ParseJson(json);
        return GameName(Str(w, "class"), Str(w, "title"), Fullscreen(w));
    } catch (const std::string&) {
        return {};
    }
}

std::string Window::GuessGame() const { return GameName(app, title, fullscreen); }

std::string Window::Program() const {
    if (pid <= 0) return {};
    const std::string proc = "/proc/" + std::to_string(pid);
    std::error_code   ec;
    const std::string exe = std::filesystem::read_symlink(proc + "/exe", ec).string();
    if (exe.find("wine") == std::string::npos) return exe;
    std::ifstream in(proc + "/cmdline", std::ios::binary);
    std::string   first;
    std::getline(in, first, '\0');
    std::replace(first.begin(), first.end(), '\\', '/');
    // Wine's Z: is the root; a path of another drive is found from the folder the game runs in.
    if (first.size() > 2 && (first[0] == 'Z' || first[0] == 'z') && first[1] == ':') return first.substr(2);
    if (!first.empty() && first[0] == '/' && first.find("wine") == std::string::npos) return first;
    const std::string folder = std::filesystem::read_symlink(proc + "/cwd", ec).string();
    const std::string name = first.substr(first.rfind('/') + 1);
    return folder.empty() ? exe : folder + "/" + (name.empty() ? app : name);
}

std::vector<Window> WindowsFromHyprland(const std::string& clients, const std::string& monitors) {
    std::vector<Window> out;
    try {
        std::map<int, std::string> names;
        for (const JsonValue& m : ParseJson(monitors).arr) names[static_cast<int>(Num(m, "id"))] = Str(m, "name");
        for (const JsonValue& c : ParseJson(clients).arr) {
            const JsonValue* mapped = c.Find("mapped");
            if (mapped && !mapped->b) continue;
            Window w;
            w.id    = std::strtoull(Str(c, "address").c_str(), nullptr, 16);
            w.app   = Str(c, "class");
            w.title = Str(c, "title");
            w.pid   = static_cast<int>(Num(c, "pid"));
            const JsonValue *at = c.Find("at"), *size = c.Find("size");
            if (at && at->arr.size() == 2) w.x = static_cast<int>(at->arr[0].num), w.y = static_cast<int>(at->arr[1].num);
            if (size && size->arr.size() == 2) w.width = static_cast<int>(size->arr[0].num), w.height = static_cast<int>(size->arr[1].num);
            w.monitor    = names[static_cast<int>(Num(c, "monitor"))];
            w.fullscreen = Fullscreen(c);
            w.focused    = c.Find("focusHistoryID") && Num(c, "focusHistoryID") == 0;
            out.push_back(std::move(w));
        }
    } catch (const std::string&) {
    }
    return out;
}

std::vector<Window> ListWindows() {
    if (const std::string clients = AskHyprland("j/clients"); !clients.empty()) return WindowsFromHyprland(clients, AskHyprland("j/monitors"));
    std::vector<Window> out;
    if (const std::string tree = AskSway(); !tree.empty()) {
        try {
            InTree(ParseJson(tree), out);
        } catch (const std::string&) {
        }
    }
    return out;
}

void Notify(const std::string& title, const std::string& body, bool problem) {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return;
    GVariantBuilder hints;
    g_variant_builder_init(&hints, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&hints, "{sv}", "urgency", g_variant_new_byte(problem ? 2 : 1));
    g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string("io.github.zyrecx.Ombra"));
    // Bodies are markup: a file name may hold & or <.
    gchar* escaped = g_markup_escape_text(body.c_str(), -1);
    g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                           "org.freedesktop.Notifications", "Notify",
                           g_variant_new("(susssasa{sv}i)", "Ombra", 0u, "io.github.zyrecx.Ombra", title.c_str(), escaped, nullptr,
                                         &hints, problem ? 8000 : 4000),
                           nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
    g_dbus_connection_flush_sync(bus, nullptr, nullptr);
    g_free(escaped);
    g_object_unref(bus);
}

}  // namespace ombra::lin
