// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image.h"

namespace Vulkan {
class Instance;
class Scheduler;
} // namespace Vulkan

namespace Port {

/// An image and what an upscaler has to know about it. Inputs are in the layout for reading in
/// shaders, the output is in the general layout. A frame may use only the top left part.
struct UpscalerImage {
    vk::Image image;
    vk::ImageView view;
    vk::Format format;
    vk::Extent2D size;
};

/// What the surfaces are made of, for an upscaler that also takes the noise out of traced light.
struct UpscalerGuides {
    UpscalerImage diffuse_albedo;
    UpscalerImage specular_albedo;
    UpscalerImage normal_roughness;
};

struct UpscalerFrame {
    UpscalerImage color;
    UpscalerImage depth;
    UpscalerImage motion; ///< To where a pixel was a frame earlier, in pixels.
    UpscalerImage output;
    vk::Extent2D render_size; ///< The part of the inputs that is in use.
    vk::Extent2D output_size; ///< And that of the output.
    std::array<float, 2> jitter; ///< How far the scene is moved for this frame, in pixels.
    float seconds;               ///< Since the previous frame.
    float near_plane;
    float far_plane;
    bool reset; ///< Nothing of the previous frames can be used.
    /// With these the color is linear, has no upper limit, and is full of noise.
    const UpscalerGuides* guides;
};

/// One library that upscales.
class UpscalerBackend {
public:
    virtual ~UpscalerBackend() = default;

    /// Whether it knows what to do with guides.
    virtual bool CanReconstruct() const {
        return false;
    }

    /// What the light in the picture is like.
    enum class Light {
        Calm,       ///< As the game makes it.
        Flickering, ///< Traced and filtered, but some noise is left.
        Noisy,      ///< Not even filtered. The frames come with guides.
    };

    /// Prepares for these sizes. The GPU is idle at this point.
    virtual bool Resize(vk::CommandBuffer cmdbuf, vk::Extent2D render, vk::Extent2D output,
                        Light light) = 0;

    /// Records the work for a frame.
    virtual bool Evaluate(vk::CommandBuffer cmdbuf, const UpscalerFrame& frame) = 0;
};

/// These return nothing when the library or the GPU support is missing.
std::unique_ptr<UpscalerBackend> CreateFsr(const Vulkan::Instance& instance);
std::unique_ptr<UpscalerBackend> CreateDlss(const Vulkan::Instance& instance);

/// True when the graphics card can do DLSS, but its library is missing.
bool IsDlssMissing();

/// The same for Ray Reconstruction, when DLSS itself is in use.
bool IsReconstructionMissing();
/// True when DLSS is in use and has Ray Reconstruction.
bool HasReconstruction();

/// The device extensions DLSS needs on top of those of the runtime.
std::span<const char* const> DlssDeviceExtensions();

/// Replaces the game's temporal antialiasing with an upscaler.
///
/// The game's pass reads the finished scene in HDR, depth, velocity and the offset by which the
/// camera is jittered. In its place the scene is passed on as it is, and the other inputs are kept.
/// The rest of the game's effects then run at the resolution of the scene. The last pass, which
/// sharpens the picture and brings it to the size of the output, reads the upscaled picture
/// instead.
class Upscaler {
public:
    // Hashes of the game's pixel shaders.
    static constexpr u64 TemporalPass = 0x61499cb8;
    static constexpr u64 FinalPass = 0x996b0b16;

    explicit Upscaler(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler);
    ~Upscaler();

    /// Follows the settings. False while the game's own antialiasing is in use.
    bool IsEnabled();

    /// Draws the scene as it is. Has to be called while its target is being rendered to.
    void DrawScene(vk::ImageView color, vk::Extent2D size);

    /// Keeps the inputs of a frame. The constants are those of the game's temporal pass.
    void KeepInputs(vk::ImageView depth, vk::ImageView velocity, vk::Extent2D size,
                    std::span<const float, 52> constants);

    /// Whether DLSS wants to take the noise out of traced light by itself.
    bool Reconstructs() const;

    /// Keeps the diffuse and the specular color of the surfaces, and their normals with the
    /// roughness. Without them a frame is upscaled as usual. They are in the general layout.
    void KeepGuides(const std::array<vk::Image, 3>& images, vk::Extent2D size);

    /// Upscales the finished scene, which `view_format` is read as. Returns nothing when there are
    /// no inputs for this frame.
    vk::ImageView Upscale(const UpscalerImage& scene, vk::Format view_format,
                          vk::Extent2D output_size);

private:
    struct OwnImage {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
        /// What the game reads, by format. It may take the values for sRGB.
        std::vector<std::pair<vk::Format, vk::UniqueImageView>> read_views;
        vk::Format format;
        vk::Extent2D size;

        operator UpscalerImage() const {
            return {image.image, *view, format, size};
        }
    };

    void CreatePipelines();
    vk::Pipeline ScenePipeline();
    OwnImage CreateImage(vk::Format format, vk::Extent2D size, const char* name);
    vk::ImageView ReadView(OwnImage& image, vk::Format format);
    void Reserve(OwnImage& image, vk::Format format, vk::Extent2D size, const char* name);
    void Barrier(vk::ImageLayout from, vk::ImageLayout to, std::span<const vk::Image> images);
    void Copy(vk::Image from, vk::Image to, vk::Extent2D size);
    void ConvertColor(vk::ImageView from, vk::ImageView to, vk::Extent2D size, bool is_back);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;

    int choice{-1}; ///< The setting the backend was made for.
    int dlss_version{};
    std::unique_ptr<UpscalerBackend> backend;
    bool ready{};        ///< The backend is set up for the current sizes.
    UpscalerBackend::Light light{}; ///< And for this.

    vk::UniqueDescriptorSetLayout inputs_set_layout;
    vk::UniquePipelineLayout inputs_layout;
    vk::UniquePipeline inputs_pipeline;
    vk::UniqueDescriptorSetLayout color_set_layout;
    vk::UniquePipelineLayout color_layout;
    vk::UniquePipeline color_pipeline;
    vk::UniqueDescriptorSetLayout scene_set_layout;
    vk::UniquePipelineLayout scene_layout;
    vk::UniquePipeline scene_pipeline;

    // DLSS keeps handles to the views of all images it has seen, and mistakes a new view for an old
    // one when Vulkan gives it the same number. So it only sees these, and they stay for as long as
    // the backend does.
    OwnImage color;
    OwnImage motion;
    OwnImage depth;
    OwnImage output;
    OwnImage linear_color;
    OwnImage linear_output;
    std::array<OwnImage, 3> guides;
    std::vector<OwnImage> outgrown;

    OwnImage enlarged; ///< The result when the scene is larger than the output of the game.
    vk::Format last_scene_format{};
    vk::Extent2D render_size{};
    vk::Extent2D last_output_size{};

    bool has_inputs{};
    bool has_guides{};
    bool had_guides{};
    bool reset{true};
    std::array<float, 2> jitter{};
    float near_plane{};
    float far_plane{};
    std::chrono::steady_clock::time_point last_time{};
};

} // namespace Port
