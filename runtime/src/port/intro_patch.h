// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

/// True when the functions that show the warning, the logo and the scenes are where they should be.
bool IsKnownIntro(const Patcher& patcher);

/// Lets the player skip what comes before the title and the opening scene, as the settings say.
void SkipIntros(const Patcher& patcher);

} // namespace Port
