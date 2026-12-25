// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "port/menu_flow_patch.h"

namespace Port {

namespace {

// Menus are graphs of nodes. The node that plays an animation has a function that is called when
// one of its inputs is triggered, and another in each frame until the animation has ended. It can
// be told not to start again what already plays, but then it also forgets what it was waiting for:
// its end is never reported, and what comes next never happens. A button that is pressed less than
// half a second before the warning or a logo at the start goes away by itself does that, and leaves
// the screen black forever.
constexpr u32 TriggerPlay = 0x11cbac0;
constexpr u32 FindLabel = 0x11cbdf0;
// push rbp; mov rbp, rsp; push r15; push r14; push r13; push r12
constexpr std::array<u8, 12> TriggerStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57,
                                          0x41, 0x56, 0x41, 0x55, 0x41, 0x54};
constexpr std::array<u8, 7> FindLabelStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41};

// In a node:
constexpr u32 PlayInput = 0x118;
constexpr u32 StartedOutput = 0x1c8;
constexpr u32 OnlyNewLabel = 0x32b;
constexpr u32 Playing = 0x458; // The animations whose end it waits for, and their number.
constexpr u32 PlayingCount = 0x460;
// Virtual functions, of a node and of an animation:
constexpr u32 TriggerOutput = 0xf8;
constexpr u32 CurrentLabel = 0x1f0;

using Trigger = bool(PS4_SYSV_ABI*)(u8* node, u8* input);

VAddr image{};
Trigger original_trigger{};

/// The function as it was: the instructions that the jump replaced, and then the rest.
struct Original : Xbyak::CodeGenerator {
    explicit Original(VAddr function) : CodeGenerator{4096} {
        for (const u8 byte : TriggerStart) {
            db(byte);
        }
        mov(rax, function + TriggerStart.size());
        jmp(rax);
    }
};

template <typename T>
T Read(const u8* address) {
    T value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

template <typename Function>
Function Virtual(const u8* object, u32 offset) {
    return Read<Function>(Read<const u8*>(object) + offset);
}

bool AlreadyPlays(u8* node) {
    const u32 count = Read<u32>(node + PlayingCount);
    if (!node[OnlyNewLabel] || count == 0) {
        return false;
    }
    const auto find_label = reinterpret_cast<u32(PS4_SYSV_ABI*)(u8*)>(image + FindLabel);
    const u32 label = find_label(node);
    const std::span animations{Read<u8* const*>(node + Playing), count};
    return std::ranges::all_of(animations, [label](u8* animation) {
        return Virtual<u32(PS4_SYSV_ABI*)(u8*)>(animation, CurrentLabel)(animation) == label;
    });
}

/// Returns true when the node wants to be called in each frame.
bool PS4_SYSV_ABI OnTrigger(u8* node, u8* input) {
    if (input != node + PlayInput || !AlreadyPlays(node)) {
        return original_trigger(node, input);
    }
    LOG_INFO(Loader, "A menu animation was started again while it plays");
    using Output = void(PS4_SYSV_ABI*)(u8* node, u8* output, u64);
    Virtual<Output>(node, TriggerOutput)(node, node + StartedOutput, 0);
    return true;
}

} // namespace

bool IsKnownMenuFlow(const Patcher& patcher) {
    return patcher.Holds(TriggerPlay, TriggerStart) && patcher.Holds(FindLabel, FindLabelStart);
}

void KeepMenusGoing(const Patcher& patcher) {
    image = patcher.Address(0);
    static const Original original{patcher.Address(TriggerPlay)};
    original_trigger = original.getCode<Trigger>();
    std::array<u8, 12> jump{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
    const auto target = &OnTrigger;
    std::memcpy(&jump[2], &target, sizeof(target)); // mov rax, target; jmp rax
    patcher.Write(TriggerPlay, jump);
}

} // namespace Port
