// The Games list (ombra/games.h) on Linux: what Steam and Heroic installed, and the user's own decisions.
#pragma once

#include "linux/desktop.h"
#include "ombra/games.h"

#include <mutex>
#include <string>
#include <vector>

namespace ombra::lin {

class Games {
public:
    void                   Rescan();
    void                   SetDecisions(std::vector<GameEntry> decisions);
    std::vector<GameEntry> List() const;
    // The name of the game this window is, empty when it isn't one. What the list doesn't know is told by the window.
    std::string            NameOf(const Window& window, GameVerdict* verdict = nullptr) const;

private:
    mutable std::mutex     mutex_;
    std::vector<GameEntry> detected_, decisions_, merged_;
};

}  // namespace ombra::lin
