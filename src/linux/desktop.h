// What the engine asks of the desktop: which game is in front, and notifications.
#pragma once

#include <string>

namespace ombra::lin {

// The name of the game in front, for a clip's name and folder: a fullscreen window, or one Steam or Wine started.
// Empty when there is none, or when the desktop doesn't tell (only Hyprland and Sway do).
std::string GameInFront();
// The same from Hyprland's activewindow answer, for tests.
std::string GameFromHyprland(const std::string& json);

// Shows a notification.
void Notify(const std::string& title, const std::string& body, bool problem = false);

}  // namespace ombra::lin
