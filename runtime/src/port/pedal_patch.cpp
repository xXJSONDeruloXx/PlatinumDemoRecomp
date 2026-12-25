// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>

#include "port/controls.h"
#include "port/pedal_patch.h"

namespace Port {

namespace {

// Vehicles are driven with two functions that take one value from the state of the pad in use:
//
//   lea rax, [active pad]; movsxd rcx, [which button]; movsxd rax, [rax]; imul rax, rax, 74h
//   add rax, [pads]; vmovss xmm0, [rax+rcx*4+4]; ret
constexpr u32 ActivePad = 0x313ddc4;
constexpr u32 Pads = 0x313db98;
constexpr u32 PadSize = 0x74;
constexpr u32 Buttons = 4;
constexpr u32 LeftStickY = 0x68; ///< -1 is up.

struct Pedal {
    u32 function;
    u32 button; ///< Where the number of its button is.
    std::array<u8, 7> start;
};
constexpr Pedal Brake{0x2395e0, 0x3a7da34, {0x48, 0x8d, 0x05, 0xdd, 0x47, 0xf0, 0x02}};
constexpr Pedal Accelerator{0x239610, 0x3a7da40, {0x48, 0x8d, 0x05, 0xad, 0x47, 0xf0, 0x02}};

VAddr image;

template <typename T>
T Read(VAddr address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

float Press(const Pedal& pedal, float direction) {
    const VAddr pad = image + Pads + Read<s32>(image + ActivePad) * PadSize;
    const float button = Read<float>(pad + Buttons + Read<s32>(image + pedal.button) * 4);
    if (!Controls::IsKeyboardInUse()) {
        return button; // The stick of a controller steers, and is rarely exactly level.
    }
    // With a key for steering held as well, the stick points diagonally.
    const float key = Read<float>(pad + LeftStickY) * direction > 0.3f ? 1.0f : 0.0f;
    return std::max(button, key);
}

float PS4_SYSV_ABI ReadBrake(void*) {
    return Press(Brake, 1.0f);
}

float PS4_SYSV_ABI ReadAccelerator(void*) {
    return Press(Accelerator, -1.0f);
}

void Replace(const Patcher& patcher, const Pedal& pedal, float(PS4_SYSV_ABI* with)(void*)) {
    std::array<u8, 12> jump{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
    std::memcpy(&jump[2], &with, sizeof(with)); // mov rax, with; jmp rax
    patcher.Write(pedal.function, jump);
}

} // namespace

bool IsKnownPedals(const Patcher& patcher) {
    return patcher.Holds(Brake.function, Brake.start) &&
           patcher.Holds(Accelerator.function, Accelerator.start);
}

void AttachKeysToPedals(const Patcher& patcher) {
    image = patcher.Address(0);
    Replace(patcher, Brake, &ReadBrake);
    Replace(patcher, Accelerator, &ReadAccelerator);
}

} // namespace Port
