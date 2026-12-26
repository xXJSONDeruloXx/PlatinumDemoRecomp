// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <span>
#include <unordered_map>
#include <vector>
#include "common/types.h"

namespace Port {

/// The shaders in the player's copy of the game: those in its archives and those in its executable.
class GameShaders {
public:
    explicit GameShaders(const std::filesystem::path& game);

    /// The code of a shader, by the hash that its header holds. Empty if the game doesn't have it.
    std::span<const u32> Find(u64 hash) const;

    size_t Size() const {
        return shaders.size();
    }

private:
    std::unordered_map<u64, std::vector<u32>> shaders;
};

} // namespace Port
