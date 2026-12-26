// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"

namespace Port {

/// True when the function that numbers the signals between the GPU's queues is where it is expected.
bool IsKnownSignals(const Patcher& patcher);

/// Makes graphics commands always wait for the compute work they were meant to wait for.
void KeepSignalNumbers(const Patcher& patcher);

} // namespace Port
