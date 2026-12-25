// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"
#include "port/settings.h"

namespace Port {

/// True when the code that draws the movies of the interface is the one that MoveHud changes.
bool IsKnownHud(const Patcher& patcher);

/// Lets the parts of the interface that belong to an edge of the screen move there when the output
/// isn't 16:9. ScaleInterface has the layout in the middle; the setting chooses between the two.
void MoveHud(const Patcher& patcher, Settings::Size output);

} // namespace Port
