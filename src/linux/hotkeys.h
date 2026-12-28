// The shortcuts of the settings, held by the desktop: Hyprland binds a key to a command while it runs. On
// others the user binds the commands in the desktop's own settings.
#pragma once

#include "ombra/config.h"

#include <mutex>
#include <string>
#include <vector>

namespace ombra::lin {

struct Binding {
    std::string key;   // "hotkeys.save_replay"
    std::string spec;  // "Alt+F10"
    std::string command;
    bool        ok = false;
    bool        ours = false;  // bound by this engine, to be taken back by it
};

// "Alt+F10" as Hyprland writes it: "ALT + F10".
std::string HyprlandKeys(const std::string& spec);

class Hotkeys {
public:
    ~Hotkeys();
    void Apply(const Config& config);
    void Suspend(bool on);  // while the overlay records a new one
    void Check();           // binds again what a reload of the desktop's settings dropped; cheap
    std::vector<Binding> Bindings() const;
    bool                 Suspended() const;

private:
    void Bind(Binding& b);
    void Unbind(Binding& b);

    mutable std::mutex   mutex_;
    std::vector<Binding> bindings_;
    bool                 suspended_ = false;
};

}  // namespace ombra::lin
