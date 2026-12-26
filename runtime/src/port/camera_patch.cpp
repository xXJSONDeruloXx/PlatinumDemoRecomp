// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <numbers>
#include <xbyak/xbyak.h>

#include "common/assert.h"
#include "port/camera_patch.h"
#include "port/mouse.h"
#include "port/settings.h"

namespace Port {

namespace {

struct Turn {
    float yaw;   ///< To the left.
    float pitch; ///< Up.
};

Turn TakeMouseTurn() {
    constexpr float radians_per_pixel = 0.0008f;
    const Settings& settings = GetSettings();
    const Mouse::Motion motion = Mouse::Take();
    const float scale = radians_per_pixel * settings.mouse_sensitivity;
    return {-motion.x * scale, (settings.mouse_invert_y ? motion.y : -motion.y) * scale};
}

using Clock = std::chrono::steady_clock;
Clock::time_point last_aimed{};

bool IsAiming() {
    return Clock::now() - last_aimed < std::chrono::milliseconds{100};
}

void* turned_camera{}; ///< The one that the player turns, also when it isn't used right now.

void PS4_SYSV_ABI TurnCamera(void* camera, void* time, Turn* turn) {
    turned_camera = camera;
    if (IsAiming()) {
        return; // This camera goes on unseen behind the one that aims, which has the mouse.
    }
    const Turn mouse = TakeMouseTurn();
    turn->yaw += mouse.yaw;
    turn->pitch += mouse.pitch;
}

/// Calls a virtual function of an object of the game.
template <typename Result, typename... Args>
Result Call(void* object, u32 offset, Args... args) {
    const auto* const functions = *static_cast<const u8* const*>(object);
    Result(PS4_SYSV_ABI * function)(void*, Args...);
    std::memcpy(&function, functions + offset, sizeof(function));
    return function(object, args...);
}

/// Finds where Noctis turns to while he aims a throw. False when he stays as he is.
bool PS4_SYSV_ABI TurnAim(void* stick, void* noctis, float* yaw) {
    constexpr float pi = std::numbers::pi_v<float>;
    const auto now = Clock::now();
    const float seconds =
        std::min(std::chrono::duration<float>{now - last_aimed}.count(), 1.0f / 30.0f);
    // The game can take a frame to turn him, so his own angle only counts at the start.
    static float wanted;
    if (!IsAiming()) {
        wanted = Call<const float*>(noctis, 0x170)[1];
    }
    last_aimed = now;

    const float mouse = TakeMouseTurn().yaw;
    wanted = std::remainder(wanted + mouse, 2 * pi);
    *yaw = wanted;
    if (!Call<bool>(stick, 0x120)) {
        return mouse != 0.0f;
    }
    // The stick only counts when it points to the left or right of him. The game turns him by an
    // eighth of the angle to the stick in each frame, which is made to be the same at any rate.
    const float side = std::abs(Call<float>(stick, 0x138, noctis));
    if (side >= pi / 4 && side <= pi * 3 / 4) {
        const float angle = std::remainder(Call<float>(stick, 0x130) - wanted, 2 * pi);
        wanted += angle * (1.0f - std::pow(1.0f - 0.125f, seconds * 30.0f));
        *yaw = wanted;
    }
    return true;
}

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

// While a throw is aimed, this looks at the left stick and turns Noctis. The camera follows him.
//
//   2f0b7f  mov rdi, [r15+1d8h]; mov rax, [rdi]; call [rax+120h]    is the stick tilted?
//   ...                                                             (r15+188h is Noctis)
//   2f0ca3  call 22e3e0                                             ([rbp-3d8h], yaw, 1, 0)
//   2f0ca8
constexpr u32 AimBegin = 0x2f0b7f;
constexpr u32 AimEnd = 0x2f0ca8;
constexpr u32 SetYaw = 0x22e3e0;
constexpr std::array<u8, 40> AimOriginal{
    0x49, 0x8b, 0xbf, 0xd8, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x07, 0xff, 0x90, 0x20, 0x01,
    0x00, 0x00, 0x84, 0xc0, 0x0f, 0x84, 0x11, 0x01, 0x00, 0x00, 0x49, 0x8b, 0xbf, 0xd8,
    0x01, 0x00, 0x00, 0x49, 0x8b, 0xb7, 0x88, 0x01, 0x00, 0x00, 0x48, 0x8b};

struct AimCode : Xbyak::CodeGenerator {
    explicit AimCode(const Patcher& patcher)
        : CodeGenerator{AimEnd - AimBegin, reinterpret_cast<void*>(patcher.Address(AimBegin))} {
        const auto* const end = reinterpret_cast<const void*>(patcher.Address(AimEnd));
        mov(rdi, ptr[r15 + 0x1d8]);
        mov(rsi, ptr[r15 + 0x188]);
        lea(rdx, ptr[rbp - 0x400]);
        mov(rax, reinterpret_cast<u64>(&TurnAim));
        call(rax);
        test(al, al);
        jz(end);
        mov(rdi, ptr[rbp - 0x3d8]);
        test(rdi, rdi);
        jz(end);
        vmovss(xmm0, ptr[rbp - 0x400]);
        mov(esi, 1);
        xor_(edx, edx);
        call(reinterpret_cast<const void*>(patcher.Address(SetYaw)));
        jmp(end);
    }
};

// In each frame the view takes over where the active camera is, and its vertical angle in radians.
//
//   df3776  vmovss xmm0, [rsp+a0h]        the angle
//   df377f  mov rdi, r14                  the camera
//   df3782  vmovss [r13+1d4h], xmm0       (r13 is the view)
//   df378b
constexpr u32 ViewAngle = 0xdf3776;
constexpr std::array<u8, 21> ViewAngleOriginal{0xc5, 0xfa, 0x10, 0x84, 0x24, 0xa0, 0x00,
                                               0x00, 0x00, 0x4c, 0x89, 0xf7, 0xc4, 0xc1,
                                               0x7a, 0x11, 0x85, 0xd4, 0x01, 0x00, 0x00};

/// Only the camera that the player turns changes. Those of the scenes and of the title stay as they
/// were made.
float PS4_SYSV_ABI FieldOfView(float angle, void* camera) {
    if (camera != turned_camera) {
        return angle;
    }
    const float wider = static_cast<float>(GetSettings().field_of_view) / 100.0f;
    return 2 * std::atan(std::tan(angle / 2) * wider);
}

struct ViewAngleCode : Xbyak::CodeGenerator {
    explicit ViewAngleCode(const Patcher& patcher) : CodeGenerator{4096} {
        vmovss(xmm0, ptr[rsp + 8 + 0xa0]);
        mov(rdi, r14);
        sub(rsp, 8);
        mov(rax, reinterpret_cast<u64>(&FieldOfView));
        call(rax);
        add(rsp, 8);
        vmovss(ptr[r13 + 0x1d4], xmm0);
        mov(rdi, r14);
        ret();

        std::array<u8, ViewAngleOriginal.size()> call_it{0x48, 0xb8, 0, 0, 0,    0,
                                                         0,    0,    0, 0, 0xff, 0xd0};
        std::fill(call_it.begin() + 12, call_it.end(), u8{0x90});
        const auto target = getCode();
        std::memcpy(&call_it[2], &target, sizeof(target)); // mov rax, target; call rax; nop...
        patcher.Write(ViewAngle, call_it);
    }
};

/// Runs TurnCamera and then the function it was put in front of.
struct Stub : Xbyak::CodeGenerator {
    Stub(const TurnFunction& function, VAddr address) : CodeGenerator{4096} {
        push(rdi);
        push(rsi);
        push(rdx); // Three registers and the return address: the stack is aligned.
        mov(rax, reinterpret_cast<u64>(&TurnCamera));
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
    return patcher.Holds(AimBegin, AimOriginal) && patcher.Holds(ViewAngle, ViewAngleOriginal) &&
           std::ranges::all_of(TurnFunctions, [&](const TurnFunction& function) {
               return patcher.Holds(function.address, function.start);
           });
}

void ApplyFieldOfView(const Patcher& patcher) {
    static const ViewAngleCode code{patcher};
}

void AttachMouseToCamera(const Patcher& patcher) {
    const AimCode aim{patcher};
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
