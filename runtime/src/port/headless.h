// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

namespace Port {

/// Lets the game run for a test while somebody works on the same computer: its window is never
/// shown, so it can't take the focus or the mouse. Sound goes nowhere, and real controllers are
/// left alone. tools/harness sends input and asks for pictures. Call it before SDL starts.
void StartHeadless();

bool IsHeadless();

/// Shows a message, or only logs it when nobody is there to read it.
void ShowError(const std::string& text);

} // namespace Port
