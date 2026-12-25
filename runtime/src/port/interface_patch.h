// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "port/guest_patcher.h"
#include "port/settings.h"

namespace Port {

/// True when the interface code is the one that ScaleInterface changes.
bool IsKnownInterface(const Patcher& patcher);

/// Scales the interface, which is laid out for 1920x1080 pixels, to the output and centres it.
void ScaleInterface(const Patcher& patcher, Settings::Size output);

} // namespace Port
