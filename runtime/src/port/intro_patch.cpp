// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>

#include "common/logging/log.h"
#include "port/guest_detour.h"
#include "port/intro_patch.h"
#include "port/settings.h"

namespace Port {

namespace {

// The warning and the logo before the title are menus, and those are graphs of nodes. Some play an
// animation, and others wait for some seconds. While such a node is busy, the game calls a function
// of it in each frame that returns false when it is done and has told the next node.
constexpr u32 TriggerPlay = 0x11cbac0; // (node, input)
constexpr u32 UpdatePlay = 0x11cc060;
constexpr u32 UpdateWait = 0x7b4c20;
// push rbp; mov rbp, rsp; push r15; push r14; push r13; push r12
constexpr std::array<u8, 12> UpdatePlayStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57,
                                             0x41, 0x56, 0x41, 0x55, 0x41, 0x54};
// push rbp; mov rbp, rsp; push r14; push rbx; mov rbx, rdi; cmp dword [rbx+198h], 0
constexpr std::array<u8, 17> UpdateWaitStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89,
                                             0xfb, 0x83, 0xbb, 0x98, 0x01, 0x00, 0x00, 0x00};
constexpr u32 StopInput = 0x170; // Of a node that plays.
constexpr u32 LabelToPlay = 0x330;
constexpr u32 WaitTime = 0x19c; // Of a node that waits, in seconds.
constexpr u32 WaitTimeLeft = 0x1b0;

// The animations in the order in which they come. A console from Japan or China shows another
// warning than one from elsewhere.
enum Label : u32 {
    JapanWarningIn = 0x1900145b,
    JapanWarningOut = 0x1900145d,
    WarningIn = 0x1900145e,
    WarningOut = 0x19001460,
    ChinaWarningIn = 0x19001d11,
    ChinaWarningOut = 0x19001d13,
    LogoIn = 0x19001461,
    LogoOut = 0x19001463,
};
constexpr std::array Labels{JapanWarningIn, JapanWarningOut, WarningIn, WarningOut,
                            ChinaWarningIn, ChinaWarningOut, LogoIn,    LogoOut};
constexpr float LongestWait = 5.0f; ///< Longer ones that run at the time have another purpose.

// What plays the scenes is updated by the first function. The other is what the pause menu calls to
// skip the scene that runs: it fades out for that many frames of the console, and does nothing when
// there is none.
constexpr u32 UpdateScene = 0x3de860;
constexpr u32 SkipScene = 0x3df380;
// push rbp; mov rbp, rsp; push r15; push r14; push r13; push r12
constexpr std::array<u8, 12> UpdateSceneStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57,
                                              0x41, 0x56, 0x41, 0x55, 0x41, 0x54};
// push rbp; mov rbp, rsp; push rbx; push rax
constexpr std::array<u8, 6> SkipSceneStart{0x55, 0x48, 0x89, 0xe5, 0x53, 0x50};
constexpr u32 SceneId = 0xa0;
constexpr u32 SceneState = 0xb0;
constexpr s32 SceneRuns = 2;
// PD16_00DEM16_OPENING and PD16_00DEM16_01, in which Noctis wakes up.
constexpr std::array OpeningScenes{16975957, 16956566};
constexpr s32 FadeFrames = 10;

using Update = bool(PS4_SYSV_ABI*)(u8* object, u64 argument);

VAddr image{};
Update update_play{};
Update update_wait{};
Update update_scene{};

template <typename T>
T Read(const u8* address) {
    T value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

bool is_before_title{}; ///< From the first animation of the warning to the last of the logo.

bool PS4_SYSV_ABI OnUpdatePlay(u8* node, u64 argument) {
    const auto label = Read<Label>(node + LabelToPlay);
    if (GetSettings().skip_intros == Settings::PlayIntros ||
        !std::ranges::contains(Labels, label)) {
        return update_play(node, argument);
    }
    is_before_title = label != LogoOut;
    // An animation that has been stopped counts as finished.
    const auto trigger = reinterpret_cast<Update>(image + TriggerPlay);
    trigger(node, reinterpret_cast<u64>(node + StopInput));
    return update_play(node, argument);
}

bool PS4_SYSV_ABI OnUpdateWait(u8* node, u64 argument) {
    if (is_before_title && Read<float>(node + WaitTime) <= LongestWait) {
        std::memset(node + WaitTimeLeft, 0, sizeof(float));
    }
    return update_wait(node, argument);
}

bool PS4_SYSV_ABI OnUpdateScene(u8* scene, u64 argument) {
    if (GetSettings().skip_intros == Settings::SkipLogosAndOpening &&
        Read<s32>(scene + SceneState) == SceneRuns &&
        std::ranges::contains(OpeningScenes, Read<s32>(scene + SceneId))) {
        LOG_INFO(Loader, "The opening scene {} is skipped", Read<s32>(scene + SceneId));
        reinterpret_cast<void(PS4_SYSV_ABI*)(s32)>(image + SkipScene)(FadeFrames);
    }
    return update_scene(scene, argument);
}

} // namespace

bool IsKnownIntro(const Patcher& patcher) {
    return patcher.Holds(UpdatePlay, UpdatePlayStart) &&
           patcher.Holds(UpdateWait, UpdateWaitStart) &&
           patcher.Holds(UpdateScene, UpdateSceneStart) && patcher.Holds(SkipScene, SkipSceneStart);
}

void SkipIntros(const Patcher& patcher) {
    image = patcher.Address(0);
    static const Detour<Update> play{patcher, UpdatePlay, UpdatePlayStart, &OnUpdatePlay};
    static const Detour<Update> wait{patcher, UpdateWait, UpdateWaitStart, &OnUpdateWait};
    static const Detour<Update> scene{patcher, UpdateScene, UpdateSceneStart, &OnUpdateScene};
    update_play = play.Original();
    update_wait = wait.Original();
    update_scene = scene.Original();
}

} // namespace Port
