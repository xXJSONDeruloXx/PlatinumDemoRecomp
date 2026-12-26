// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "port/chapters.h"

namespace Port::Chapters {

namespace {

// The levels of the demo tell each other by events what has happened. An event is only a number.
// This function puts one into the list of an event manager; what waits for it wakes up in the next
// frame. When a chapter tells that it has ended, the level that links them fades out, loads the
// next one and puts the player there, wherever the player was.
//
//   3a93ff0                               pointer to the manager
constexpr u32 RaiseEvent = 0x1ef9a00;
constexpr u32 EventManager = 0x3a93ff0;
// push rbp; mov rbp, rsp; push r15; push r14; push r13; push r12; push rbx; push rax; mov r12, rdi
constexpr std::array<u8, 17> RaiseStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41,
                                        0x55, 0x41, 0x54, 0x53, 0x50, 0x49, 0x89, 0xfc};
constexpr size_t Moved = 12; ///< Bytes that make room for the jump: the first six instructions.

using Raise = void(PS4_SYSV_ABI*)(void* manager, u32 event, void* arguments);

struct Link {
    Chapter chapter;
    u32 started;
    u32 ended;
};
constexpr std::array Links{
    Link{Chapter::Forest, 0, 16944866},         // PD_PLAN_03_ENDED, and nothing at the start
    Link{Chapter::Room, 16944867, 16944868},    // PD_PLAN_04_STARTED, PD_PLAN_04_ENDED
    Link{Chapter::City, 16944400, 16944864},    // PD_PLAN_02_...
    Link{Chapter::Citadel, 16944869, 16961976}, // PD_PLAN_05_...
};
constexpr u32 Restarted = 16961978; // PD_RESTART: the title is back.
// WM_G_PLAT_MENUENTRY_KEYHELP_ON: the player can move. The forest is where that happens first.
constexpr u32 PlayerCanMove = 16967049;

VAddr image{};
Raise original_raise{};
std::atomic<Chapter> current{Chapter::Title};
std::atomic<Chapter> wanted{Chapter::Title};
std::atomic<Chapter> left{Chapter::Title}; ///< The chapter that was told to have ended.
std::atomic<std::chrono::steady_clock::time_point> arrived{};

/// The function as it was: the instructions that the jump replaced, and then the rest.
struct Original : Xbyak::CodeGenerator {
    explicit Original(VAddr function) : CodeGenerator{4096} {
        for (size_t i = 0; i < Moved; ++i) {
            db(RaiseStart[i]);
        }
        mov(rax, function + Moved);
        jmp(rax);
    }
};

void PS4_SYSV_ABI OnRaise(void* manager, u32 event, void* arguments) {
    for (const auto& link : Links) {
        if (event == link.started || (event == PlayerCanMove && current.load() == Chapter::Title &&
                                      link.chapter == Chapter::Forest)) {
            LOG_INFO(Loader, "Chapter {} has started", static_cast<int>(link.chapter));
            current = link.chapter;
            arrived = std::chrono::steady_clock::now();
        }
    }
    if (event == Restarted) {
        current = Chapter::Title;
        wanted = Chapter::Title;
        left = Chapter::Title;
    }
    original_raise(manager, event, arguments);
}

} // namespace

bool IsKnown(const Patcher& patcher) {
    return patcher.Holds(RaiseEvent, RaiseStart);
}

void Patch(const Patcher& patcher) {
    image = patcher.Address(0);
    static const Original original{patcher.Address(RaiseEvent)};
    original_raise = original.getCode<Raise>();
    std::array<u8, Moved> jump{0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
    const auto target = &OnRaise;
    std::memcpy(&jump[2], &target, sizeof(target)); // mov rax, target; jmp rax
    patcher.Write(RaiseEvent, jump);
}

Chapter Current() {
    return current;
}

void GoTo(Chapter chapter) {
    wanted = chapter;
}

bool IsGoing() {
    return wanted.load() > current.load();
}

void OnFrame() {
    using namespace std::chrono_literals;
    const Chapter now = current;
    // What a chapter does at its start has to be over before it can end.
    if (now == Chapter::Title || wanted.load() <= now || left == now ||
        std::chrono::steady_clock::now() - arrived.load() < 2s) {
        return;
    }
    for (const auto& link : Links) {
        if (link.chapter == now) {
            left = now;
            void* manager;
            std::memcpy(&manager, reinterpret_cast<const void*>(image + EventManager),
                        sizeof(manager));
            OnRaise(manager, link.ended, nullptr);
        }
    }
}

} // namespace Port::Chapters
