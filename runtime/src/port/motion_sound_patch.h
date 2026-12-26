// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

/// True when the function that finds the sounds of a moving body is where it is expected.
bool IsKnownMotionSound(const Patcher& patcher);

/// Lets characters make the sounds of the console at every frame rate.
void KeepMotionSounds(const Patcher& patcher);

} // namespace Port
