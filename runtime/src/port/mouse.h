// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

struct SDL_Window;
union SDL_Event;

namespace Port {

/// Collects how far the mouse moved, for the camera to take each frame.
class Mouse {
public:
    static void Start(SDL_Window* window);

    /// True when nothing else has to see the event.
    static bool HandleEvent(const SDL_Event& event);

    /// Holds the pointer while the game is played and frees it for the menu. Can be called from
    /// any thread.
    static void Update();

    /// True while the pointer is held, so that clicks belong to the game.
    static bool IsHeld();

    /// Adds a motion, in pixels to the right and down.
    static void Add(float x, float y);

    struct Motion {
        float x; ///< Pixels to the right.
        float y; ///< Pixels down.
    };
    /// What was collected since the last call. Motion from a time when nobody asked, such as a
    /// pause or a film scene, is dropped.
    static Motion Take();
};

} // namespace Port
