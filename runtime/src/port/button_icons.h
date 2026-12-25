// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image.h"

namespace Vulkan {
class Instance;
class Runtime;
class Scheduler;
} // namespace Vulkan

namespace Port {

/// Shows the player's own buttons or keys in the game's prompts. All of these come from one texture,
/// and draws that read it get another one that is drawn here.
class ButtonIcons {
public:
    explicit ButtonIcons(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime);
    ~ButtonIcons();

    /// Returns what to read in place of this image, or nothing. It is in the layout for reading in
    /// shaders.
    vk::ImageView Replace(const VideoCore::Image& image, const VideoCore::ImageViewInfo& view);

private:
    struct Sheet {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
        VideoCore::ImageViewInfo view_info;
        u32 bindings_version{};
    };

    bool IsButtonSheet(const VideoCore::Image& image);
    void Draw(Sheet& sheet, bool is_keyboard, const VideoCore::ImageViewInfo& view);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    std::array<Sheet, 2> sheets; ///< For an Xbox controller, and for keyboard and mouse.
    std::vector<u8> original;
    u64 checked_image{};
    bool is_button_sheet{};
};

} // namespace Port
