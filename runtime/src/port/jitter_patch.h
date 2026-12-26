// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

/// True when the functions that move the picture by parts of a pixel are where they are expected.
bool IsKnownJitter(const Patcher& patcher);

/// Lets the picture be moved to more places than the 8 that the game knows.
void ExtendJitter(const Patcher& patcher);

/// Chooses how many places there are, for an upscaler that makes `ratio` times as many rows as the
/// scene has. 1 is what the game does.
void SetJitterFor(float ratio);

} // namespace Port
