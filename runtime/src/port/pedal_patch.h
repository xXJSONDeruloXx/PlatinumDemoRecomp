// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

/// True when the functions that read the pedals of a vehicle are where they are expected.
bool IsKnownPedals(const Patcher& patcher);

/// Lets the keys that walk forward and back accelerate and brake as well.
void AttachKeysToPedals(const Patcher& patcher);

} // namespace Port
