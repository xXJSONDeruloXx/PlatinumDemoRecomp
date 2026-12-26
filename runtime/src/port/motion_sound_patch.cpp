// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <xbyak/xbyak.h>

#include "port/motion_sound_patch.h"

namespace Port {

namespace {

// Nobody placed the sounds of footsteps, landings, clothes, swinging arms and falling bodies by hand.
// The sound engine finds them in the movement: it keeps where the parts of a body were, takes their
// speed and acceleration from the last few frames, and looks for what a landing or a swing is like.
// Some of its limits are for the way between two frames, at the 30 frames a second of the console.
// With more frames a foot never goes that far in one of them, counts as resting, and doesn't scrape
// over the ground when a jump or a roll begins. So the engine only looks as often as it did there,
// and gets the time since it last did. A time of zero makes it do nothing.
//
//   69880  push rbp; mov rbp, rsp; push r15; push r14; push r13; push r12
constexpr u32 FindSounds = 0x69880;
constexpr std::array<u8, 12> FindSoundsOriginal{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57,
                                                0x41, 0x56, 0x41, 0x55, 0x41, 0x54};
constexpr float Interval = 1.0f / 30.0f;

// The body says when it was moved to another place, which is no movement.
constexpr u32 BodyFlags = 0x364;
constexpr u8 WasMoved = 2;

float PS4_SYSV_ABI TimeSinceLastLook(VAddr finder, VAddr body, float frame_time) {
    struct Pending {
        float time;
        u8 flags;
    };
    static std::mutex mutex;
    static std::unordered_map<VAddr, Pending> all_pending;

    if (!(frame_time > 0.0f)) {
        return frame_time;
    }
    auto* flags = reinterpret_cast<u8*>(body + BodyFlags);
    std::scoped_lock lock{mutex};
    auto& pending = all_pending[finder];
    pending.time += frame_time;
    pending.flags |= *flags & WasMoved;
    if (pending.time + frame_time / 2.0f < Interval) {
        return 0.0f;
    }
    *flags |= pending.flags;
    const float time = pending.time;
    pending = {};
    return time;
}

struct FindSoundsCode : Xbyak::CodeGenerator {
    explicit FindSoundsCode(const Patcher& patcher) : CodeGenerator{4096} {
        push(rdi);
        push(rsi);
        push(rdx);
        push(rcx);
        push(r8);
        mov(rax, reinterpret_cast<u64>(&TimeSinceLastLook));
        call(rax);
        pop(r8);
        pop(rcx);
        pop(rdx);
        pop(rsi);
        pop(rdi);
        for (const u8 byte : FindSoundsOriginal) {
            db(byte);
        }
        mov(rax, patcher.Address(FindSounds + FindSoundsOriginal.size()));
        jmp(rax);
    }
};

} // namespace

bool IsKnownMotionSound(const Patcher& patcher) {
    return patcher.Holds(FindSounds, FindSoundsOriginal);
}

void KeepMotionSounds(const Patcher& patcher) {
    static const FindSoundsCode find_sounds{patcher};
    std::array<u8, 12> jump{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0}; // mov rax, ...; jmp rax
    const auto* code = find_sounds.getCode();
    std::memcpy(&jump[2], &code, sizeof(code));
    patcher.Write(FindSounds, jump);
}

} // namespace Port
