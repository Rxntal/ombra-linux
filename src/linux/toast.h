// The popups of Ombra's own events (ombra/toast_events.h): `ombra-ui --toast` draws them. Without it the
// desktop's notifications say the same.
#pragma once

#include "ombra/config.h"

#include <string>

namespace ombra::lin {

// `event` shown, heard or neither, as its row of the settings has it. `files`: the clips it is about.
void ShowToast(const Config& config, const std::string& event, double seconds, const std::string& game, int files);

// The desktop's own notification for `event`.
void NotifyEvent(const std::string& event, const std::string& detail);

}  // namespace ombra::lin
