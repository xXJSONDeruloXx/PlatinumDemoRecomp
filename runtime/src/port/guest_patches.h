// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "port/settings.h"

namespace Port {

/// Size of the primary monitor in pixels.
Settings::Size MonitorSize();

/// Memory the game needs on top of what the console gives it, for larger render targets.
u64 ExtraGameMemory(const Settings& settings, Settings::Size monitor);

/// Applies the settings that live in the game's own code. Called once, after the executable is
/// mapped and before any of it runs.
void PatchGuest(VAddr image_base, u64 image_size, const Settings& settings, Settings::Size monitor);

} // namespace Port
