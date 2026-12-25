// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

/// True when the functions that play the animations of menus are where they are expected.
bool IsKnownMenuFlow(const Patcher& patcher);

/// Keeps a menu from waiting forever for an animation that is started twice.
void KeepMenusGoing(const Patcher& patcher);

} // namespace Port
