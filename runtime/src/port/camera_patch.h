// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

bool IsKnownCamera(const Patcher& patcher);

/// Lets the mouse turn the camera.
void AttachMouseToCamera(const Patcher& patcher);

/// Widens or narrows what the player's camera sees, as the settings say.
void ApplyFieldOfView(const Patcher& patcher);

} // namespace Port
