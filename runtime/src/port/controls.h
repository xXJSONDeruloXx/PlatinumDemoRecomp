// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <SDL3/SDL_events.h>

namespace Port::Controls {

/// What the player holds. The game's prompts show the buttons of this.
enum class Device {
    Keyboard,
    Xbox,
    PlayStation,
};

/// Follows which device was used last.
void NoteInput(const SDL_Event& event);

/// The device to show in prompts: the one chosen in the settings, or the one that was used last.
Device ShownDevice();

/// True when the last input came from the keyboard or the mouse.
bool IsKeyboardInUse();

/// Something the player does with a key. Names the button of the controller as in the file with the
/// bindings.
struct Action {
    const char* button;
    const char* label;
};
std::span<const Action> Actions();

/// Reads the file with the bindings again. The runtime calls this when it has read it as well.
void LoadBindings();

/// Goes up with every change of the bindings.
std::uint32_t BindingsVersion();

/// The key for a button of the controller, or nothing. When there are several it is the first one.
std::string KeyOf(const std::string& button);

/// Gives a button of the controller this key. If the key did something else, that gets the old key.
void SetKey(const std::string& button, const std::string& key);

void ResetKeys();

/// Names the key or mouse button that an event presses, or nothing.
std::string PressedKey(const SDL_Event& event);

} // namespace Port::Controls
