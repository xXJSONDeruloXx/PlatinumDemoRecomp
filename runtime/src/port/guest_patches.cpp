// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <SDL3/SDL_video.h>

#include "common/logging/log.h"
#include "port/guest_patches.h"

namespace Port {

namespace {

// The function at 0x392320 fills the engine's graphics settings: the output size twice, the render
// height from a start-up option (the options themselves were compiled out of the demo) and the
// render width from that height and an aspect ratio constant that nothing else reads.
//
//   392411  mov dword [rbp-98h], 1920     output width
//   39241b  mov dword [rbp-90h], 1920
//   392425  mov dword [rbp-94h], 1080     output height
//   39242f  mov dword [rbp-8Ch], 1080
//   3923e6  mov ecx, [r15+108h]           render height
//   392439  mov ecx, [r15+10Ch]           anisotropic filtering
//   2cc8b7c float 16/9
constexpr u32 OutputWidthA = 0x392411;
constexpr u32 OutputWidthB = 0x39241b;
constexpr u32 OutputHeightA = 0x392425;
constexpr u32 OutputHeightB = 0x39242f;
constexpr u32 LoadRenderHeight = 0x3923e6;
constexpr u32 LoadAnisotropy = 0x392439;
constexpr u32 AspectConstant = 0x2cc8b7c;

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
    void Write(u32 address, const T& value) const {
        std::memcpy(reinterpret_cast<void*>(base + address), &value, sizeof(value));
    }

    /// Replaces the 7 byte `mov ecx, [r15+disp32]` with `mov ecx, value` and a 2 byte nop.
    void LoadEcx(u32 address, u32 value) const {
        std::array<u8, 7> code{0xb9, 0, 0, 0, 0, 0x66, 0x90};
        std::memcpy(&code[1], &value, sizeof(value));
        Write(address, code);
    }

private:
    VAddr base;
    u64 size;
};

bool IsKnownVersion(const Patcher& patcher) {
    constexpr std::array<u8, 40> output_size{
        0xc7, 0x85, 0x68, 0xff, 0xff, 0xff, 0x80, 0x07, 0x00, 0x00, //
        0xc7, 0x85, 0x70, 0xff, 0xff, 0xff, 0x80, 0x07, 0x00, 0x00, //
        0xc7, 0x85, 0x6c, 0xff, 0xff, 0xff, 0x38, 0x04, 0x00, 0x00, //
        0xc7, 0x85, 0x74, 0xff, 0xff, 0xff, 0x38, 0x04, 0x00, 0x00};
    constexpr std::array<u8, 7> render_height{0x41, 0x8b, 0x8f, 0x08, 0x01, 0x00, 0x00};
    constexpr std::array<u8, 7> anisotropy{0x41, 0x8b, 0x8f, 0x0c, 0x01, 0x00, 0x00};
    constexpr std::array<u8, 4> aspect{0x39, 0x8e, 0xe3, 0x3f};
    return patcher.Holds(OutputWidthA, output_size) &&
           patcher.Holds(LoadRenderHeight, render_height) &&
           patcher.Holds(LoadAnisotropy, anisotropy) && patcher.Holds(AspectConstant, aspect);
}

} // namespace

Settings::Size MonitorSize() {
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    if (!mode) {
        return {1920, 1080};
    }
    return {static_cast<int>(mode->w * mode->pixel_density),
            static_cast<int>(mode->h * mode->pixel_density)};
}

void PatchGuest(VAddr image_base, u64 image_size, const Settings& settings,
                Settings::Size monitor) {
    const Patcher patcher{image_base, image_size};
    if (!IsKnownVersion(patcher)) {
        LOG_ERROR(Loader, "This is not version 01.00 of the demo: it runs without the port's "
                          "picture settings");
        return;
    }

    const Settings::Size output = settings.Output(monitor);
    const int render_height = settings.RenderHeight(output);
    constexpr u32 immediate = 6; // Offset of the value inside `mov dword [rbp+disp32], imm32`.
    patcher.Write(OutputWidthA + immediate, static_cast<u32>(output.width));
    patcher.Write(OutputWidthB + immediate, static_cast<u32>(output.width));
    patcher.Write(OutputHeightA + immediate, static_cast<u32>(output.height));
    patcher.Write(OutputHeightB + immediate, static_cast<u32>(output.height));
    patcher.LoadEcx(LoadRenderHeight, static_cast<u32>(render_height));
    patcher.LoadEcx(LoadAnisotropy, static_cast<u32>(settings.anisotropy));
    patcher.Write(AspectConstant, output.Aspect());
    LOG_INFO(Loader, "Output {}x{}, scene height {}, anisotropic filtering {}x", output.width,
             output.height, render_height, settings.anisotropy);
}

} // namespace Port
