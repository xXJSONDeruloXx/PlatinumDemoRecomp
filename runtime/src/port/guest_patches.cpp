// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_video.h>
#include <xbyak/xbyak.h>

#include "common/alignment.h"
#include "common/logging/log.h"
#include "port/camera_patch.h"
#include "port/chapters.h"
#include "port/game_folder.h"
#include "port/guest_patcher.h"
#include "port/guest_patches.h"
#include "port/hud_patch.h"
#include "port/interface_patch.h"
#include "port/intro_patch.h"
#include "port/jitter_patch.h"
#include "port/menu_flow_patch.h"
#include "port/motion_sound_patch.h"
#include "port/pedal_patch.h"
#include "port/signal_patch.h"

namespace Port {

namespace {

// The function at 0x392320 fills the engine's graphics settings: the size of the scene at the
// start, the largest and the smallest size of the scene. Some buffers keep the size they need at
// the start, and a larger scene later loses the GPU. So the engine starts with the largest size and
// shrinks before the first frame. The smallest height is a start-up option (the options themselves
// were compiled out of the demo) and its width comes from an aspect ratio constant that nothing
// else reads.
//
//   392411  mov dword [rbp-98h], 1920     width at the start
//   39241b  mov dword [rbp-90h], 1920     largest width
//   392425  mov dword [rbp-94h], 1080     height at the start
//   39242f  mov dword [rbp-8Ch], 1080     largest height
//   3923e6  mov ecx, [r15+108h]           smallest height
//   392439  mov ecx, [r15+10Ch]           anisotropic filtering
//   2cc8b7c float 16/9
constexpr u32 SceneWidth = 0x392411;
constexpr u32 LargestSceneWidth = 0x39241b;
constexpr u32 SceneHeight = 0x392425;
constexpr u32 LargestSceneHeight = 0x39242f;
constexpr u32 LoadSmallestHeight = 0x3923e6;
constexpr u32 LoadAnisotropy = 0x392439;
constexpr u32 AspectConstant = 0x2cc8b7c;

// In each frame 0x23068d0 looks at the time the console's GPU took and moves the size of the scene
// between the largest and the smallest one, in steps of 32 pixels. Every step makes all render
// targets anew. The port decides on the size itself and only keeps the part that changes it.
//
//   2306a05                               changes the size to r14d x r15d, with a step in ecx
//   2306ac0                               the end
constexpr u32 AdaptSceneSize = 0x23068d0;
constexpr u32 ChooseSceneSize = 0x23068de; // Everything is saved and the stack is aligned here.
constexpr u32 ChangeSceneSize = 0x2306a05;
constexpr u32 KeepSceneSize = 0x2306ac0;
constexpr std::array<u8, 34> AdaptOriginal{
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x53, 0x50, 0x48, 0x89, 0xfb, 0x8b, 0x73, 0x18, 0x44, 0x8b, 0x4b, 0x1c,
    0x8b, 0x7b, 0x20, 0x44, 0x8b, 0x73, 0x28, 0x8b, 0x43, 0x24};

/// Returns the size the scene should get, with the height in the upper half, or 0 to keep it.
u64 PS4_SYSV_ABI NewSceneSize(u32 width, u32 height) {
    using Clock = std::chrono::steady_clock;
    static Settings::Size wanted{};
    static Clock::time_point wanted_since{};
    Chapters::OnFrame();
    const auto size = SceneSize();
    const auto now = Clock::now();
    if (size.width != wanted.width || size.height != wanted.height) {
        // The first change comes before anything is drawn, so it doesn't wait.
        wanted_since = wanted.width ? now : Clock::time_point{};
        wanted = size;
    }
    // While the player moves the slider, wait for where it stops.
    if ((static_cast<u32>(size.width) == width && static_cast<u32>(size.height) == height) ||
        now - wanted_since < std::chrono::milliseconds{250}) {
        return 0;
    }
    LOG_INFO(Render, "The scene changes from {}x{} to {}x{}", width, height, size.width,
             size.height);
    return static_cast<u64>(size.height) << 32 | static_cast<u32>(size.width);
}

struct SceneSizeCode : Xbyak::CodeGenerator {
    explicit SceneSizeCode(const Patcher& patcher)
        : CodeGenerator{ChangeSceneSize - ChooseSceneSize,
                        reinterpret_cast<void*>(patcher.Address(ChooseSceneSize))} {
        mov(rbx, rdi);
        mov(edi, ptr[rbx + 0x18]);
        mov(esi, ptr[rbx + 0x1c]);
        mov(rax, reinterpret_cast<u64>(&NewSceneSize));
        call(rax);
        test(rax, rax);
        jz(reinterpret_cast<const void*>(patcher.Address(KeepSceneSize)));
        mov(r14d, eax);
        shr(rax, 32);
        mov(r15d, eax);
        xor_(ecx, ecx);
        jmp(reinterpret_cast<const void*>(patcher.Address(ChangeSceneSize)));
    }
};

// The picture is shown in one of the 30 video modes listed at 0x310e420, which the game looks up by
// height and 16:9 width. Number 10 is 1920x1080: it gets the new size and is always picked.
//
//   391f77  lea rcx, [rip+2d7c4a2h]       start of the search, which ends at 391fba with the
//                                         number in ebx
struct VideoMode {
    u32 width;
    u32 height;
    u32 aspect; ///< 0 is 4:3, 1 is 16:9 and 2 takes it from the size.

    bool operator==(const VideoMode&) const = default;
};
constexpr VideoMode FullHd{1920, 1080, 1};
constexpr u32 FullHdMode = 0x310e510;
constexpr u32 FindMode = 0x391f77;
constexpr std::array<u8, 7> FindModeOriginal{0x48, 0x8d, 0x0d, 0xa2, 0xc4, 0xd7, 0x02};
constexpr std::array<u8, 7> FindModeFixed{0xbb, 10, 0, 0, 0, 0xeb, 0x3c}; // mov ebx, 10; jmp 391fba

// The main loop measures the real time since the last frame in units of 1/300000 s. A step shorter
// than one frame at the target rate of 30 FPS is stretched to it, which speeds the game up when
// frames come faster, and a step may be rounded to whole ticks. Always taking these two jumps uses
// the measured time as it is; the limit of three frames for a long step stays.
//
//   3d28e9  jge 3d28fe                    skips stretching the step
//   3d291d  jle 3d2951                    skips rounding the step
constexpr u32 SkipStretch = 0x3d28e9;
constexpr u32 SkipRounding = 0x3d291d;

// Each frame ends at 0x3a2b40, which waits until ceil(50 / target rate) vblanks have passed since
// the frame began: two of them at 30 FPS. With 0 instead of 50 it waits for one.
//
//   3a2b74  cmp eax, 50
constexpr u32 CompareVblanks = 0x3a2b74;

// All render targets come from one pool of 350 MB, enough for 1920x1080, which is handed out in
// blocks of 256 KB tracked by a bitmap with room for 2048 of them. Larger pictures need more than
// the 512 MB that allows, so the pool grows with the picture and its blocks become 1 MB.
constexpr u32 LoadPoolSize = 0x22f35ce; // mov edx, 15e00000h
constexpr u32 OriginalPoolSize = 0x15e00000;
constexpr u32 MaxPoolSize = 0x7ff00000;

template <typename T>
struct Constant {
    u32 address;
    T original;
    T replacement;
};

constexpr std::array PoolBlockMasks{
    Constant<u32>{0x23c2687, 0x3ffff, 0xfffff},       // add r14, 3ffffh
    Constant<u32>{0x23c26d0, 0xfffc0000, 0xfff00000}, // and rax, fffc0000h
    Constant<u32>{0x23c2af5, 0x3ffff, 0xfffff},       // add rdx, 3ffffh
    Constant<u32>{0x23c2b95, 0x3ffff, 0xfffff},       // add rdx, 3ffffh
    Constant<u32>{0x23c2c42, 0x3ffff, 0xfffff},       // add rdx, 3ffffh
    Constant<u32>{0x23c2ccd, 0x3ffff, 0xfffff},       // add rax, 3ffffh
    Constant<u32>{0x23c30ce, 0xffffc000, 0xfffff000}, // mov ecx, ffffc000h
};

constexpr std::array PoolBlockShifts{
    Constant<u8>{0x23c2726, 0x12, 0x14}, // shr r14, 12h
    Constant<u8>{0x23c2b00, 0x12, 0x14}, // shr rdx, 12h
    Constant<u8>{0x23c2b9c, 0x12, 0x14}, // shr rdx, 12h
    Constant<u8>{0x23c2c49, 0x12, 0x14}, // shr rdx, 12h
    Constant<u8>{0x23c2c7b, 0x12, 0x14}, // shl edi, 12h
    Constant<u8>{0x23c2cd4, 0x12, 0x14}, // shr rax, 12h
    Constant<u8>{0x23c2d0f, 0x12, 0x14}, // shl r11d, 12h
    Constant<u8>{0x23c30e5, 0x12, 0x14}, // shr r9, 12h
    Constant<u8>{0x23c30e9, 0x0e, 0x0c}, // shl r10, 0eh
};

// Each scene begins with a drawing area of 4096x4096, which shrinks to the size of the targets. It
// cuts off wider pictures, so it begins at the most the hardware can do.
constexpr std::array SceneAreas{
    Constant<u32>{0x23dabd7, 4096, 16384}, // mov dword [rbx+d4h], 4096
    Constant<u32>{0x23dabe1, 4096, 16384}, // mov dword [rbx+d8h], 4096
    Constant<u32>{0x23e5fdf, 4096, 16384}, // mov dword [3aba8b0h], 4096
    Constant<u32>{0x23e5fe9, 4096, 16384}, // mov dword [3aba8b4h], 4096
    Constant<u32>{0x23e7f47, 4096, 16384}, // mov dword [3ac3c24h], 4096
    Constant<u32>{0x23e7f51, 4096, 16384}, // mov dword [3ac3c28h], 4096
    Constant<u32>{0x23e9b94, 4096, 16384}, // mov dword [3ac3c24h], 4096
    Constant<u32>{0x23e9b9e, 4096, 16384}, // mov dword [3ac3c28h], 4096
    Constant<u32>{0x23e9ba8, 4096, 16384}, // mov dword [3aba8b0h], 4096
    Constant<u32>{0x23e9bb2, 4096, 16384}, // mov dword [3aba8b4h], 4096
};

/// Bytes of render target memory the engine needs for this picture, at any render scale.
u64 PoolSize(const Settings& settings, Settings::Size output) {
    constexpr u64 console_pixels = 1920 * 1080;
    constexpr u64 rounding_loss = 64_MB; // Blocks of 1 MB waste more than blocks of 256 KB.
    const u64 output_pixels = u64(output.width) * output.height;
    const auto scene = Settings::LargestRenderSize(output);
    const u64 scene_pixels = u64(scene.width) * scene.height;
    const u64 pixels = std::max(output_pixels, scene_pixels);
    if (pixels <= console_pixels) {
        return OriginalPoolSize;
    }
    const u64 wanted = OriginalPoolSize * pixels / console_pixels + rounding_loss;
    return std::min<u64>(Common::AlignUp(wanted, 1_MB), MaxPoolSize);
}

bool IsKnownVersion(const Patcher& patcher) {
    const auto is_original = [&]<typename T>(const Constant<T>& constant) {
        return patcher.HoldsValue(constant.address, constant.original);
    };
    if (!patcher.HoldsValue(FullHdMode, FullHd) ||
        !patcher.HoldsValue(FindMode, FindModeOriginal) || !IsKnownInterface(patcher) ||
        !IsKnownHud(patcher) || !IsKnownCamera(patcher) || !IsKnownPedals(patcher) ||
        !IsKnownMenuFlow(patcher) || !IsKnownIntro(patcher) || !Chapters::IsKnown(patcher) ||
        !IsKnownSignals(patcher) || !IsKnownJitter(patcher) || !IsKnownMotionSound(patcher) ||
        !patcher.HoldsValue(LoadPoolSize + 1, OriginalPoolSize) ||
        !std::ranges::all_of(PoolBlockMasks, is_original) ||
        !std::ranges::all_of(PoolBlockShifts, is_original) ||
        !std::ranges::all_of(SceneAreas, is_original)) {
        return false;
    }
    constexpr std::array<u8, 40> scene_size{
        0xc7, 0x85, 0x68, 0xff, 0xff, 0xff, 0x80, 0x07, 0x00, 0x00, //
        0xc7, 0x85, 0x70, 0xff, 0xff, 0xff, 0x80, 0x07, 0x00, 0x00, //
        0xc7, 0x85, 0x6c, 0xff, 0xff, 0xff, 0x38, 0x04, 0x00, 0x00, //
        0xc7, 0x85, 0x74, 0xff, 0xff, 0xff, 0x38, 0x04, 0x00, 0x00};
    constexpr std::array<u8, 7> smallest_height{0x41, 0x8b, 0x8f, 0x08, 0x01, 0x00, 0x00};
    constexpr std::array<u8, 7> anisotropy{0x41, 0x8b, 0x8f, 0x0c, 0x01, 0x00, 0x00};
    constexpr std::array<u8, 4> aspect{0x39, 0x8e, 0xe3, 0x3f};
    constexpr std::array<u8, 3> vblanks{0x83, 0xf8, 0x32};
    constexpr std::array<u8, 2> stretch{0x7d, 0x13};
    constexpr std::array<u8, 2> rounding{0x7e, 0x32};
    return patcher.Holds(SceneWidth, scene_size) && patcher.Holds(AdaptSceneSize, AdaptOriginal) &&
           patcher.Holds(CompareVblanks, vblanks) && patcher.Holds(SkipStretch, stretch) &&
           patcher.Holds(SkipRounding, rounding) &&
           patcher.Holds(LoadSmallestHeight, smallest_height) &&
           patcher.Holds(LoadAnisotropy, anisotropy) && patcher.Holds(AspectConstant, aspect);
}

} // namespace

Settings::Size MonitorSize() {
    // Asked once: SDL counts every start of its video system in 8 bits, and starting it again after
    // 256 of them destroys the window.
    static const Settings::Size size = []() -> Settings::Size {
        SDL_InitSubSystem(SDL_INIT_VIDEO);
        const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        if (!mode) {
            return {1920, 1080};
        }
        return {static_cast<int>(mode->w * mode->pixel_density),
                static_cast<int>(mode->h * mode->pixel_density)};
    }();
    return size;
}

u64 ExtraGameMemory(const Settings& settings, Settings::Size monitor) {
    const Settings::Size output = settings.Output(monitor);
    return PoolSize(settings, output) - OriginalPoolSize;
}

void PatchGuest(VAddr image_base, u64 image_size, const Settings& settings,
                Settings::Size monitor) {
    const Patcher patcher{image_base, image_size};
    if (!IsKnownVersion(patcher)) {
        LOG_ERROR(Loader, "This is not version 01.00 of the demo: it runs without the port's "
                          "picture settings");
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_WARNING, AppName,
            "This copy of the demo is changed, or not version 01.00. It runs as on the console: "
            "without the mouse camera and most of the picture settings.",
            nullptr);
        return;
    }

    const Settings::Size output = settings.Output(monitor);
    const Settings::Size scene = settings.RenderSize(output);
    const Settings::Size largest = Settings::LargestRenderSize(output);
    GetStartSettings() = {settings, output};
    constexpr u32 immediate = 6; // Offset of the value inside `mov dword [rbp+disp32], imm32`.
    patcher.Write(SceneWidth + immediate, static_cast<u32>(largest.width));
    patcher.Write(LargestSceneWidth + immediate, static_cast<u32>(largest.width));
    patcher.Write(SceneHeight + immediate, static_cast<u32>(largest.height));
    patcher.Write(LargestSceneHeight + immediate, static_cast<u32>(largest.height));
    const SceneSizeCode scene_size{patcher};
    patcher.Write(FullHdMode,
                  VideoMode{static_cast<u32>(output.width), static_cast<u32>(output.height), 2});
    patcher.Write(FindMode, FindModeFixed);
    ScaleInterface(patcher, output);
    MoveHud(patcher, output);
    AttachMouseToCamera(patcher);
    ApplyFieldOfView(patcher);
    AttachKeysToPedals(patcher);
    KeepMenusGoing(patcher);
    SkipIntros(patcher);
    Chapters::Patch(patcher);
    KeepSignalNumbers(patcher);
    KeepMotionSounds(patcher);
    ExtendJitter(patcher);
    patcher.LoadEcx(LoadSmallestHeight, static_cast<u32>(scene.height));
    patcher.LoadEcx(LoadAnisotropy, 16); // The setting is applied to the samplers.
    patcher.Write(AspectConstant, output.Aspect());
    for (const auto& area : SceneAreas) {
        patcher.Write(area.address, area.replacement);
    }
    const u64 pool_size = PoolSize(settings, output);
    if (pool_size != OriginalPoolSize) {
        patcher.Write(LoadPoolSize + 1, static_cast<u32>(pool_size));
        for (const auto& mask : PoolBlockMasks) {
            patcher.Write(mask.address, mask.replacement);
        }
        for (const auto& shift : PoolBlockShifts) {
            patcher.Write(shift.address, shift.replacement);
        }
    }
    constexpr u8 jump_always = 0xeb;
    patcher.Write(CompareVblanks + 2, u8{0});
    patcher.Write(SkipStretch, jump_always);
    patcher.Write(SkipRounding, jump_always);
    LOG_INFO(Loader, "Output {}x{}, scene {}x{}, anisotropic filtering {}x, render targets {} MB",
             output.width, output.height, scene.width, scene.height, settings.anisotropy,
             pool_size / 1_MB);
}

} // namespace Port
