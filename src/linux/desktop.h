// What the engine asks of the desktop: which game is in front, and notifications.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ombra::lin {

struct Window {
    uint64_t    id = 0;
    std::string app, title;  // its class or app id, and its title
    int         pid = 0;
    int         x = 0, y = 0, width = 0, height = 0;
    std::string monitor;     // Hyprland only
    bool        fullscreen = false, focused = false;
    // The program's file; a Windows game's is its .exe, not Wine's.
    std::string Program() const;
    // What its app id and title alone say: the game's name, or empty.
    std::string GuessGame() const;
};
std::vector<Window> ListWindows();  // Hyprland and Sway; elsewhere none
std::vector<Window> WindowsFromHyprland(const std::string& clients, const std::string& monitors);

// The game in front from Hyprland's activewindow answer: a fullscreen window, or one Steam or Wine started.
std::string GameFromHyprland(const std::string& json);

// Hyprland's answer to a request of its control socket ("j/monitors"); empty elsewhere.
std::string AskHyprland(const std::string& request);

// Shows a notification.
void Notify(const std::string& title, const std::string& body, bool problem = false);

}  // namespace ombra::lin
