// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstring>
#include <span>

#include "common/types.h"

namespace Port {

/// Reads and replaces parts of the game's executable, by address inside the image.
class Patcher {
public:
    Patcher(VAddr base, u64 size) : base{base}, size{size} {}

    /// True when the image holds these bytes at this address.
    bool Holds(u32 address, std::span<const u8> bytes) const {
        return address + bytes.size() <= size &&
               std::memcmp(reinterpret_cast<const void*>(base + address), bytes.data(),
                           bytes.size()) == 0;
    }

    template <typename T>
    bool HoldsValue(u32 address, const T& value) const {
        const auto bytes = std::as_bytes(std::span{&value, 1});
        return Holds(address, {reinterpret_cast<const u8*>(bytes.data()), bytes.size()});
    }

    template <typename T>
    void Write(u32 address, const T& value) const {
        std::memcpy(reinterpret_cast<void*>(base + address), &value, sizeof(value));
    }

    /// Replaces the 7 byte `mov ecx, [r15+disp32]` with `mov ecx, value` and a 2 byte nop.
    void LoadEcx(u32 address, u32 value) const {
        std::array<u8, 7> code{0xb9, 0, 0, 0, 0, 0x66, 0x90};
        std::memcpy(&code[1], &value, sizeof(value));
        Write(address, code);
    }

    /// Where a part of the image is in memory.
    VAddr Address(u32 address) const {
        return base + address;
    }

private:
    VAddr base;
    u64 size;
};

} // namespace Port
