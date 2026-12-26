// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstring>
#include <span>
#include <xbyak/xbyak.h>

#include "port/guest_patcher.h"

namespace Port {

/// Has a function of ours called in place of one of the game's, which can still be called.
template <typename Function>
class Detour : Xbyak::CodeGenerator {
public:
    /// The start is made of whole instructions that work anywhere, and has at least 12 bytes.
    Detour(const Patcher& patcher, u32 address, std::span<const u8> start, Function replacement)
        : CodeGenerator{4096} {
        for (const u8 byte : start) {
            db(byte);
        }
        jmp(ptr[rip]);
        dq(patcher.Address(address) + start.size());

        std::array<u8, 12> jump{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
        std::memcpy(&jump[2], &replacement, sizeof(replacement)); // mov rax, replacement; jmp rax
        patcher.Write(address, jump);
    }

    Function Original() const {
        return getCode<Function>();
    }
};

} // namespace Port
