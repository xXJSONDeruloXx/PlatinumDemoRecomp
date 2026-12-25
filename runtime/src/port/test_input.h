// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

struct SDL_Window;

namespace Port {

/// Lets tools/harness play with a mouse and a controller of its own, without touching the real ones
/// or needing the focus. Messages to the window carry the input.
void ListenForTestInput(SDL_Window* window);

} // namespace Port
