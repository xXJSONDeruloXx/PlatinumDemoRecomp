// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace Port {

/// The buttons of the PS4 controller that the game shows in its prompts.
enum class PadButton {
    Cross,
    Circle,
    Square,
    Triangle,
    L1,
    R1,
    L2,
    R2,
    L3,
    R3,
    Up,
    Down,
    Left,
    Right,
    LeftStick,
    RightStick,
    Touchpad,
    Options,
};

/// The picture with every button that the game's prompts use. This draws the same sheet with the
/// buttons of an Xbox controller, or with keys and mouse buttons, at any size.
struct ButtonSheet {
    static constexpr int Width = 416;
    static constexpr int Height = 384;

    enum class Style { Xbox, Keyboard };

    /// Pixels of the game's sheet, row by row in BGRA.
    std::span<const std::uint8_t> original;
    std::span<const std::uint8_t> font; ///< A TrueType font.
    Style style;
    /// Names the key for a button, as in the file with the bindings. Four keys for the left stick
    /// are separated by spaces.
    std::function<std::string(PadButton)> key_of;

    /// Returns the sheet in BGRA, this many times as large.
    std::vector<std::uint8_t> Draw(int scale) const;
};

/// What to write on a key: "lctrl" becomes "Ctrl".
std::string KeyLabel(const std::string& name);

} // namespace Port
