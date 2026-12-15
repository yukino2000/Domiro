// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"

namespace domiro::panel {
// A regular, focusable GTK3 toplevel; never a wallpaper or a passive overlay.
int run_gtk3(const Definition&, int width, int height, std::string instance_id, Emit, LocalControlHandler = {});
}
