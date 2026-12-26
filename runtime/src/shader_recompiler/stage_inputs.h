// SPDX-FileCopyrightText: Copyright 2026 PlatinumDemoRecomp
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>
#include "common/types.h"

namespace Shader {

/// What the translation of a shader reads from the memory of the running game. With a record of it,
/// the shader can be translated before the game runs. Contains descriptors, but no code.
struct StageInputs {
    struct Memory {
        VAddr address;
        std::vector<u8> bytes;
    };

    /// What a fetch shader, which the game makes for its vertex buffers, does.
    struct VertexLayout {
        std::vector<u64> attributes; ///< Of type Gcn::VertexAttribute.
        u32 code_size{};
        s8 vertex_offset_sgpr{-1};
        s8 instance_offset_sgpr{-1};
    };

    std::array<u32, 16> user_data{};
    std::vector<u32> flattened_ud_buf;
    std::vector<Memory> memory;
    VertexLayout vertex_layout;

    void Save(VAddr address, const void* data, size_t size) {
        if (std::ranges::none_of(memory, [&](const Memory& known) {
                return known.address == address && known.bytes.size() == size;
            })) {
            const auto* bytes = static_cast<const u8*>(data);
            memory.push_back({address, {bytes, bytes + size}});
        }
    }

    /// Leaves zeros where nothing was recorded.
    void Load(VAddr address, void* data, size_t size) const {
        const auto known = std::ranges::find_if(memory, [&](const Memory& entry) {
            return entry.address == address && entry.bytes.size() == size;
        });
        if (known != memory.end()) {
            std::memcpy(data, known->bytes.data(), size);
        } else {
            std::memset(data, 0, size);
        }
    }
};

} // namespace Shader
