// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

struct SDL_Window;
union SDL_Event;

namespace Port {

/// The settings menu over the game. F1, or View and Menu together on a controller, opens it.
class Menu {
public:
    /// Called once, when the window and the overlay exist.
    static void Start(SDL_Window* window);

    /// Called for every event before anything else sees it. True keeps the event from the game.
    static bool HandleEvent(SDL_Event& event);

    static bool IsOpen();
};

} // namespace Port
