// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <deque>
#include <xbyak/xbyak.h>

#include "common/assert.h"
#include "port/camera_patch.h"
#include "port/mouse.h"
#include "port/settings.h"

namespace Port {

namespace {

// Two functions add this frame's turn (camera, time, turn) to the yaw at +2290h and the pitch at
// +2294h of a camera, in radians, and then keep both inside the limits of the place: one for the
// plain camera and one for the camera behind the player. The stick reaches them as a speed that is
// smoothed and multiplied by the length of the frame. The mouse adds its angle here, so it has
// neither dead zone nor acceleration nor delay and doesn't depend on the frame rate.
struct TurnFunction {
    u32 address;
    std::array<u8, 13> start; ///< Whole instructions that work anywhere.
};
constexpr std::array TurnFunctions{
    // push rbp; mov rbp, rsp; push r15; push r14; push rbx; push rax; mov r15, rdi
    TurnFunction{0xe49b80,
                 {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xff}},
    // push rbp; mov rbp, rsp; push r15; push r14; push r13; push r12; push rbx
    TurnFunction{0xe25ee0,
                 {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53}},
};

struct Turn {
    float yaw;   ///< To the left.
    float pitch; ///< Up.
};

void PS4_SYSV_ABI AddMouse(void* camera, void* time, Turn* turn) {
    constexpr float radians_per_pixel = 0.0008f;
    const Settings& settings = GetSettings();
    const Mouse::Motion motion = Mouse::Take();
    const float scale = radians_per_pixel * settings.mouse_sensitivity;
    turn->yaw -= motion.x * scale;
    turn->pitch += (settings.mouse_invert_y ? motion.y : -motion.y) * scale;
}

/// Runs AddMouse and then the function it was put in front of.
struct Stub : Xbyak::CodeGenerator {
    Stub(const TurnFunction& function, VAddr address) : CodeGenerator{4096} {
        push(rdi);
        push(rsi);
        push(rdx); // Three registers and the return address: the stack is aligned.
        mov(rax, reinterpret_cast<u64>(&AddMouse));
        call(rax);
        pop(rdx);
        pop(rsi);
        pop(rdi);
        for (const u8 byte : function.start) {
            db(byte);
        }
        mov(rax, address + function.start.size());
        jmp(rax);
    }
};

} // namespace

bool IsKnownCamera(const Patcher& patcher) {
    return std::ranges::all_of(TurnFunctions, [&](const TurnFunction& function) {
        return patcher.Holds(function.address, function.start);
    });
}

void AttachMouseToCamera(const Patcher& patcher) {
    static std::deque<Stub> stubs;
    for (const TurnFunction& function : TurnFunctions) {
        const Stub& stub = stubs.emplace_back(function, patcher.Address(function.address));
        const u64 target = reinterpret_cast<u64>(stub.getCode());
        std::array<u8, 12> jump{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
        std::memcpy(&jump[2], &target, sizeof(target)); // mov rax, target; jmp rax
        patcher.Write(function.address, jump);
    }
}

} // namespace Port
