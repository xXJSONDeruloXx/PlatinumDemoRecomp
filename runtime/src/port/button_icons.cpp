// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <imgui.h>
#include <imgui_internal.h>
#include <xxhash.h>

#include "common/logging/log.h"
#include "port/button_icons.h"
#include "port/button_sheet.h"
#include "port/controls.h"
#include "port/settings.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Port {

namespace {

constexpr u32 SheetWidth = ButtonSheet::Width;
constexpr u32 SheetHeight = ButtonSheet::Height;
constexpr u64 SheetHash = 0xb7651bb4e1bd19fb;

constexpr vk::ImageSubresourceRange WholeImage{
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .levelCount = 1,
    .layerCount = 1,
};

/// The texture lies in memory in tiles of 8x8 pixels, which are in Z order.
std::vector<u8> Untile(const u8* tiled) {
    std::vector<u8> pixels(SheetWidth * SheetHeight * 4);
    constexpr u32 tiles_in_row = SheetWidth / 8;
    for (u32 i = 0; i < SheetWidth * SheetHeight; ++i) {
        const u32 tile = i / 64;
        u32 x = tile % tiles_in_row * 8;
        u32 y = tile / tiles_in_row * 8;
        for (u32 bit = 0; bit < 3; ++bit) {
            x += (i >> (2 * bit) & 1) << bit;
            y += (i >> (2 * bit + 1) & 1) << bit;
        }
        std::memcpy(&pixels[(y * SheetWidth + x) * 4], tiled + i * 4, 4);
    }
    return pixels;
}

std::string KeyFor(PadButton button) {
    using enum PadButton;
    switch (button) {
    case Cross:
        return Controls::KeyOf("cross");
    case Circle:
        return Controls::KeyOf("circle");
    case Square:
        return Controls::KeyOf("square");
    case Triangle:
        return Controls::KeyOf("triangle");
    case L1:
        return Controls::KeyOf("l1");
    case R1:
        return Controls::KeyOf("r1");
    case L2:
        return Controls::KeyOf("l2");
    case R2:
        return Controls::KeyOf("r2");
    case L3:
        return Controls::KeyOf("l3");
    case R3:
        return Controls::KeyOf("r3");
    case Up:
        return Controls::KeyOf("pad_up");
    case Down:
        return Controls::KeyOf("pad_down");
    case Left:
        return Controls::KeyOf("pad_left");
    case Right:
        return Controls::KeyOf("pad_right");
    case LeftStick:
        return Controls::KeyOf("axis_left_y_minus") + " " + Controls::KeyOf("axis_left_x_minus") +
               " " + Controls::KeyOf("axis_left_y_plus") + " " +
               Controls::KeyOf("axis_left_x_plus");
    case Touchpad:
        return Controls::KeyOf("touchpad_center");
    case Options:
        return Controls::KeyOf("options");
    default:
        return {};
    }
}

std::span<const u8> Font() {
    if (!ImGui::GetCurrentContext()) {
        return {};
    }
    const auto* font = ImGui::GetIO().FontDefault;
    if (!font || font->Sources.empty()) {
        return {};
    }
    const auto* source = font->Sources[0];
    return {static_cast<const u8*>(source->FontData), static_cast<std::size_t>(source->FontDataSize)};
}

} // namespace

ButtonIcons::ButtonIcons(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_} {}

ButtonIcons::~ButtonIcons() = default;

bool ButtonIcons::IsButtonSheet(const VideoCore::Image& image) {
    const auto& info = image.info;
    if (info.size.width != SheetWidth || info.size.height != SheetHeight || info.num_bits != 32 ||
        info.resources.levels != 1 || info.resources.layers != 1 ||
        info.guest_size < SheetWidth * SheetHeight * 4) {
        return false;
    }
    if (checked_image != image.image_uid) {
        checked_image = image.image_uid;
        const auto* memory = reinterpret_cast<const u8*>(info.guest_address);
        is_button_sheet = XXH3_64bits(memory, SheetWidth * SheetHeight * 4) == SheetHash;
        if (is_button_sheet && original.empty()) {
            original = Untile(memory);
        }
    }
    return is_button_sheet;
}

vk::ImageView ButtonIcons::Replace(const VideoCore::Image& image,
                                   const VideoCore::ImageViewInfo& view) {
    if (!IsButtonSheet(image)) {
        return {};
    }
    const auto device = Controls::ShownDevice();
    if (device == Controls::Device::PlayStation) {
        return {};
    }
    for (const bool is_keyboard : {false, true}) { // Both, so that a switch takes no time.
        auto& sheet = sheets[is_keyboard];
        if (!sheet.view || !(sheet.view_info == view) ||
            (is_keyboard && sheet.bindings_version != Controls::BindingsVersion())) {
            Draw(sheet, is_keyboard, view);
        }
    }
    return *sheets[device == Controls::Device::Keyboard].view;
}

void ButtonIcons::Draw(Sheet& sheet, bool is_keyboard, const VideoCore::ImageViewInfo& view) {
    const auto begun = std::chrono::steady_clock::now();
    const u32 version = Controls::BindingsVersion();
    // Twice as sharp as needed, because the game doesn't put the prompts on whole pixels.
    const int scale = std::clamp((GetStartSettings().output.height * 2 + 1079) / 1080, 1, 6);
    const auto pixels = ButtonSheet{
        .original = original,
        .font = Font(),
        .style = is_keyboard ? ButtonSheet::Style::Keyboard : ButtonSheet::Style::Xbox,
        .key_of = KeyFor,
    }.Draw(scale);

    if (sheet.image) {
        // The GPU may still read the old one.
        scheduler.DeferOperation(
            [old = std::make_shared<Sheet>(std::move(sheet))] mutable { old.reset(); });
        sheet = Sheet();
    }
    const auto device = instance.GetDevice();
    const vk::Extent3D size{SheetWidth * scale, SheetHeight * scale, 1};
    sheet.image = VideoCore::UniqueImage(device, instance.GetAllocator());
    sheet.image.Create({
        .imageType = vk::ImageType::e2D,
        .format = view.format,
        .extent = size,
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    Vulkan::SetObjectName(device, sheet.image.image, "Button icons");
    sheet.view = Vulkan::Check<"create button icons view">(device.createImageViewUnique({
        .image = sheet.image.image,
        .viewType = view.type == AmdGpu::ImageType::Color2DArray ? vk::ImageViewType::e2DArray
                                                                 : vk::ImageViewType::e2D,
        .format = view.format,
        .components = Vulkan::LiverpoolToVK::ComponentMapping(view.mapping),
        .subresourceRange = WholeImage,
    }));
    sheet.view_info = view;
    sheet.bindings_version = version;

    const auto staging =
        runtime.GetStagingPool().Request(pixels.size(), VideoCore::MemoryType::HostUncached, 16);
    std::memcpy(staging.mapped, pixels.data(), pixels.size());
    staging.Flush();

    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();
    vk::ImageMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .image = sheet.image.image,
        .subresourceRange = WholeImage,
    };
    const vk::DependencyInfo dependency{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    };
    cmdbuf.pipelineBarrier2(dependency);
    cmdbuf.copyBufferToImage(staging.buffer->Handle(), sheet.image.image,
                             vk::ImageLayout::eTransferDstOptimal,
                             vk::BufferImageCopy{
                                 .bufferOffset = staging.offset,
                                 .imageSubresource{
                                     .aspectMask = vk::ImageAspectFlagBits::eColor,
                                     .layerCount = 1,
                                 },
                                 .imageExtent = size,
                             });
    barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
    barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
    barrier.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
    barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
    barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
    barrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    cmdbuf.pipelineBarrier2(dependency);

    LOG_INFO(Render_Vulkan, "Drew the {} prompts at {}x in {} ms", is_keyboard ? "keyboard" : "Xbox",
             scale,
             std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - begun)
                 .count());
}

} // namespace Port
