#include "linux/desktop.h"

#include "ombra/json.h"

#include <gio/gio.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

std::string FocusedInTree(const JsonValue& node) {
    const JsonValue* focused = node.Find("focused");
    if (focused && focused->b && Num(node, "pid") > 0) {
        std::string      app = Str(node, "app_id");
        const JsonValue* x11 = node.Find("window_properties");
        if (app.empty() && x11) app = Str(*x11, "class");
        return GameName(app, Str(node, "name"), Num(node, "fullscreen_mode") > 0);
    }
    for (const char* list : {"nodes", "floating_nodes"})
        if (const JsonValue* children = node.Find(list))
            for (const JsonValue& child : children->arr)
                if (std::string found = FocusedInTree(child); !found.empty()) return found;
    return {};
}

}  // namespace

std::string GameFromHyprland(const std::string& json) {
    try {
        const JsonValue w = ParseJson(json);
        const JsonValue* f = w.Find("fullscreen");  // a number, a bool in old versions; 1 is only maximized
        const bool fullscreen = f && (f->type == JsonValue::Type::Bool ? f->b : f->num >= 2);
        return GameName(Str(w, "class"), Str(w, "title"), fullscreen);
    } catch (const std::string&) {
        return {};
    }
}

std::string GameInFront() {
    if (const std::string w = AskHyprland("j/activewindow"); !w.empty()) return GameFromHyprland(w);
    if (const std::string tree = AskSway(); !tree.empty()) {
        try {
            return FocusedInTree(ParseJson(tree));
        } catch (const std::string&) {
        }
    }
    return {};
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
