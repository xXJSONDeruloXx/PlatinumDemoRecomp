// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <optional>

namespace Port {

/// Name of the port, for windows and messages.
constexpr const char* AppName = "Platinum Demo Recomp";

/// Finds the player's copy of the demo: the folder of the last time, or one beside the program, or
/// one the player picks. Returns its eboot.bin, or nothing when the player gave up.
std::optional<std::filesystem::path> FindGame();

/// Checks a folder that was given on the command line and keeps it for the next time.
std::optional<std::filesystem::path> UseGameFolder(const std::filesystem::path& folder);

} // namespace Port
