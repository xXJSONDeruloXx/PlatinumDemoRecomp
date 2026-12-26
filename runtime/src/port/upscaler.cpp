// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "common/assert.h"
#include "common/logging/log.h"
#include "port/dlss_files.h"
#include "port/settings.h"
#include "port/upscaler.h"
#include "video_core/host_shaders/copy_color_frag.h"
#include "video_core/host_shaders/fs_tri_vert.h"
#include "video_core/host_shaders/reconstruct_color_comp.h"
#include "video_core/host_shaders/upscale_inputs_comp.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Port {

namespace {

using Vulkan::Check;

constexpr vk::Format SceneFormat = vk::Format::eR16G16B16A16Sfloat;

constexpr vk::ImageSubresourceRange WholeImage{
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .levelCount = 1,
    .layerCount = 1,
};

struct ColorConstants {
    s32 width;
    s32 height;
    s32 is_back;
};

struct InputConstants {
    std::array<float, 16> to_previous;
    std::array<float, 2> size;
    float use_velocity;
};

// Where the constants of the game's temporal pass hold what is needed here.
constexpr std::size_t JitterConstant = 8;
constexpr std::size_t ToPreviousConstant = 12;
constexpr std::size_t DepthScaleConstant =
    46; ///< Depth to distance: -1 / (depth * scale + offset).
constexpr std::size_t DepthOffsetConstant = 47;
constexpr std::size_t UseVelocityConstant = 49;

/// The same bits without the sRGB curve. Shaders can't write to sRGB images.
vk::Format WithoutSrgb(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8B8A8Srgb:
        return vk::Format::eR8G8B8A8Unorm;
    case vk::Format::eB8G8R8A8Srgb:
        return vk::Format::eB8G8R8A8Unorm;
    case vk::Format::eA8B8G8R8SrgbPack32:
        return vk::Format::eA8B8G8R8UnormPack32;
    default:
        return format;
    }
}

/// True when the camera is somewhere else than in the previous frame, so that nothing on the screen
/// can be found again.
bool IsCut(std::span<const float, 16> to_previous) {
    for (const float depth : {0.9f, 0.99f, 1.0f}) {
        const auto row = [&](std::size_t i) {
            return (to_previous[i] + to_previous[4 + i]) * 0.5f + to_previous[8 + i] * depth +
                   to_previous[12 + i];
        };
        const float w = row(3);
        if (!(w > 0.0f)) {
            return true;
        }
        const float x = row(0) / w - 0.5f;
        const float y = row(1) / w - 0.5f;
        if (!(x * x + y * y < 0.5f * 0.5f)) {
            return true;
        }
    }
    return false;
}

} // namespace

Upscaler::Upscaler(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {}

Upscaler::~Upscaler() = default;

bool Upscaler::IsEnabled() {
    const int wanted = GetSettings().upscaler;
    if (choice != wanted || dlss_version != DlssFiles::Version()) {
        choice = wanted;
        dlss_version = DlssFiles::Version();
        scheduler.Finish();
        backend.reset();
        outgrown.clear();
        ready = false;
        reset = true;
        has_inputs = false;
        if (wanted == Settings::UpscalerAuto || wanted == Settings::UpscalerDlss) {
            backend = CreateDlss(instance);
        }
        if (!backend && wanted != Settings::UpscalerGame) {
            backend = CreateFsr(instance);
        }
        if (backend && !inputs_pipeline) {
            CreatePipelines();
        }
    }
    return backend != nullptr;
}

bool Upscaler::Reconstructs() const {
    return backend && backend->CanReconstruct() && GetSettings().ray_reconstruction &&
           GetSettings().ray_tracing;
}

void Upscaler::CreatePipelines() {
    const auto device = instance.GetDevice();

    std::array<vk::DescriptorSetLayoutBinding, 4> bindings;
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {
            .binding = i,
            .descriptorType =
                i < 2 ? vk::DescriptorType::eSampledImage : vk::DescriptorType::eStorageImage,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        };
    }
    inputs_set_layout =
        Check<"create upscaler inputs set layout">(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor,
            .bindingCount = static_cast<u32>(bindings.size()),
            .pBindings = bindings.data(),
        }));
    const vk::PushConstantRange constants{
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .size = sizeof(InputConstants),
    };
    inputs_layout = Check<"create upscaler inputs layout">(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*inputs_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &constants,
    }));
    const auto compute = Vulkan::CompileSPV(UPSCALE_INPUTS_COMP, device);
    inputs_pipeline = Check<"create upscaler inputs pipeline">(
        device.createComputePipelineUnique({}, {
                                                   .stage{
                                                       .stage = vk::ShaderStageFlagBits::eCompute,
                                                       .module = compute,
                                                       .pName = "main",
                                                   },
                                                   .layout = *inputs_layout,
                                               }));
    device.destroyShaderModule(compute);

    const std::array color_bindings{
        vk::DescriptorSetLayoutBinding{
            .binding = 0,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        vk::DescriptorSetLayoutBinding{
            .binding = 1,
            .descriptorType = vk::DescriptorType::eStorageImage,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
    };
    color_set_layout =
        Check<"create upscaler color set layout">(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor,
            .bindingCount = static_cast<u32>(color_bindings.size()),
            .pBindings = color_bindings.data(),
        }));
    const vk::PushConstantRange color_constants{
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .size = sizeof(ColorConstants),
    };
    color_layout = Check<"create upscaler color layout">(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*color_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &color_constants,
    }));
    const auto convert = Vulkan::CompileSPV(RECONSTRUCT_COLOR_COMP, device);
    color_pipeline = Check<"create upscaler color pipeline">(
        device.createComputePipelineUnique({}, {
                                                   .stage{
                                                       .stage = vk::ShaderStageFlagBits::eCompute,
                                                       .module = convert,
                                                       .pName = "main",
                                                   },
                                                   .layout = *color_layout,
                                               }));
    device.destroyShaderModule(convert);

    const vk::DescriptorSetLayoutBinding scene_binding{
        .binding = 0,
        .descriptorType = vk::DescriptorType::eSampledImage,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment,
    };
    scene_set_layout =
        Check<"create upscaler scene set layout">(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor,
            .bindingCount = 1,
            .pBindings = &scene_binding,
        }));
    scene_layout = Check<"create upscaler scene layout">(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*scene_set_layout,
    }));

    const auto vertex = Vulkan::CompileSPV(FS_TRI_VERT, device);
    const auto fragment = Vulkan::CompileSPV(COPY_COLOR_FRAG, device);
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eVertex,
            .module = vertex,
            .pName = "main",
        },
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eFragment,
            .module = fragment,
            .pName = "main",
        },
    };
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineInputAssemblyStateCreateInfo assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    const vk::PipelineViewportStateCreateInfo viewports{};
    const vk::PipelineRasterizationStateCreateInfo rasterization{
        .polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone,
        .lineWidth = 1.0f,
    };
    const vk::PipelineMultisampleStateCreateInfo multisampling{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };
    const vk::PipelineColorBlendAttachmentState blend{
        .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                          vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
    };
    const vk::PipelineColorBlendStateCreateInfo blending{
        .attachmentCount = 1,
        .pAttachments = &blend,
    };
    const std::array dynamic_states{vk::DynamicState::eViewportWithCount,
                                    vk::DynamicState::eScissorWithCount};
    const vk::PipelineDynamicStateCreateInfo dynamic{
        .dynamicStateCount = static_cast<u32>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &SceneFormat,
    };
    scene_pipeline = Check<"create upscaler scene pipeline">(
        device.createGraphicsPipelineUnique({}, {
                                                    .pNext = &rendering,
                                                    .stageCount = static_cast<u32>(stages.size()),
                                                    .pStages = stages.data(),
                                                    .pVertexInputState = &vertex_input,
                                                    .pInputAssemblyState = &assembly,
                                                    .pViewportState = &viewports,
                                                    .pRasterizationState = &rasterization,
                                                    .pMultisampleState = &multisampling,
                                                    .pColorBlendState = &blending,
                                                    .pDynamicState = &dynamic,
                                                    .layout = *scene_layout,
                                                }));
    device.destroyShaderModule(vertex);
    device.destroyShaderModule(fragment);
}

Upscaler::OwnImage Upscaler::CreateImage(vk::Format format, vk::Extent2D size, const char* name) {
    const auto device = instance.GetDevice();
    auto usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc |
                 vk::ImageUsageFlagBits::eTransferDst;
    if (instance.IsFormatSupported(format, vk::FormatFeatureFlagBits2::eStorageImage)) {
        usage |= vk::ImageUsageFlagBits::eStorage;
    }
    OwnImage result;
    result.format = format;
    result.size = size;
    result.image = VideoCore::UniqueImage(device, instance.GetAllocator());
    result.image.Create({
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent{size.width, size.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = usage,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    Vulkan::SetObjectName(device, result.image.image, name);
    result.view = Check<"create upscaler image view">(device.createImageViewUnique({
        .image = result.image.image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = WholeImage,
    }));
    return result;
}

vk::ImageView Upscaler::ReadView(OwnImage& image, vk::Format format) {
    if (image.format == format) {
        return *image.view;
    }
    for (const auto& [view_format, view] : image.read_views) {
        if (view_format == format) {
            return *view;
        }
    }
    const vk::ImageViewUsageCreateInfo only_read{.usage = vk::ImageUsageFlagBits::eSampled};
    auto view = Check<"create upscaler image view">(instance.GetDevice().createImageViewUnique({
        .pNext = &only_read,
        .image = image.image.image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = WholeImage,
    }));
    return *image.read_views.emplace_back(format, std::move(view)).second;
}

/// Makes sure that the image is large enough. It never shrinks, and grows at most once.
void Upscaler::Reserve(OwnImage& image, vk::Format format, vk::Extent2D size, const char* name) {
    const auto fits = [&](vk::Extent2D room) {
        return size.width <= room.width && size.height <= room.height;
    };
    if (image.image.image && image.format == format && fits(image.size)) {
        return;
    }
    const auto start_output = GetStartSettings().output;
    vk::Extent2D room{static_cast<u32>(start_output.width), static_cast<u32>(start_output.height)};
    if (!fits(room)) {
        const auto largest = Settings::LargestRenderSize(start_output);
        room = vk::Extent2D{std::max(size.width, static_cast<u32>(largest.width)),
                            std::max(size.height, static_cast<u32>(largest.height))};
    }
    if (image.image.image) {
        outgrown.push_back(std::move(image));
    }
    image = CreateImage(format, room, name);
}

void Upscaler::Copy(vk::Image from, vk::Image to, vk::Extent2D size) {
    constexpr vk::ImageSubresourceLayers layers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .layerCount = 1,
    };
    const vk::ImageCopy region{
        .srcSubresource = layers,
        .dstSubresource = layers,
        .extent{size.width, size.height, 1},
    };
    scheduler.CommandBuffer().copyImage(from, vk::ImageLayout::eTransferSrcOptimal, to,
                                        vk::ImageLayout::eTransferDstOptimal, region);
}

void Upscaler::Barrier(vk::ImageLayout from, vk::ImageLayout to,
                       std::span<const vk::Image> images) {
    std::array<vk::ImageMemoryBarrier2, 4> barriers;
    for (std::size_t i = 0; i < images.size(); ++i) {
        barriers[i] = {
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .oldLayout = from,
            .newLayout = to,
            .image = images[i],
            .subresourceRange = WholeImage,
        };
    }
    scheduler.CommandBuffer().pipelineBarrier2({
        .imageMemoryBarrierCount = static_cast<u32>(images.size()),
        .pImageMemoryBarriers = barriers.data(),
    });
}

/// The images are in the layouts for reading in shaders and for everything.
void Upscaler::ConvertColor(vk::ImageView from, vk::ImageView to, vk::Extent2D size, bool is_back) {
    const vk::DescriptorImageInfo in{
        .imageView = from,
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
    };
    const vk::DescriptorImageInfo out{
        .imageView = to,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    const std::array writes{
        vk::WriteDescriptorSet{
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &in,
        },
        vk::WriteDescriptorSet{
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageImage,
            .pImageInfo = &out,
        },
    };
    const ColorConstants values{
        .width = static_cast<s32>(size.width),
        .height = static_cast<s32>(size.height),
        .is_back = is_back,
    };
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *color_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *color_layout, 0, writes);
    cmdbuf.pushConstants(*color_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(values),
                         &values);
    cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
}

void Upscaler::DrawScene(vk::ImageView color, vk::Extent2D size) {
    const auto cmdbuf = scheduler.CommandBuffer();
    const vk::DescriptorImageInfo image{
        .imageView = color,
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
    };
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, *scene_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, *scene_layout, 0,
                                vk::WriteDescriptorSet{
                                    .dstBinding = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eSampledImage,
                                    .pImageInfo = &image,
                                });
    cmdbuf.setViewportWithCount(vk::Viewport{
        .width = static_cast<float>(size.width),
        .height = static_cast<float>(size.height),
        .maxDepth = 1.0f,
    });
    cmdbuf.setScissorWithCount(vk::Rect2D{.extent = size});
    cmdbuf.draw(3, 1, 0, 0);
    scheduler.GetDynamicState().Invalidate();
}

void Upscaler::KeepInputs(vk::ImageView depth_view, vk::ImageView velocity_view, vk::Extent2D size,
                          std::span<const float, 52> constants) {
    if (render_size != size) {
        render_size = size;
        ready = false;
    }
    Reserve(motion, vk::Format::eR16G16Sfloat, size, "Upscaler motion");
    Reserve(depth, vk::Format::eR32Sfloat, size, "Upscaler depth");
    scheduler.EndRendering();

    InputConstants values{
        .size{static_cast<float>(size.width), static_cast<float>(size.height)},
        .use_velocity = constants[UseVelocityConstant],
    };
    const auto to_previous = constants.subspan<ToPreviousConstant, 16>();
    std::ranges::copy(to_previous, values.to_previous.begin());
    reset |= IsCut(to_previous);
    jitter = {constants[JitterConstant] * values.size[0],
              constants[JitterConstant + 1] * values.size[1]};
    near_plane = 1.0f / constants[DepthOffsetConstant];
    far_plane = 1.0f / std::max(constants[DepthOffsetConstant] + constants[DepthScaleConstant],
                                1.0f / 100000.0f);

    const std::array images{motion.image.image, depth.image.image};
    Barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral, images);

    const std::array infos{
        vk::DescriptorImageInfo{
            .imageView = depth_view,
            .imageLayout = vk::ImageLayout::eDepthStencilReadOnlyOptimal,
        },
        vk::DescriptorImageInfo{
            .imageView = velocity_view,
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        },
        vk::DescriptorImageInfo{
            .imageView = *motion.view,
            .imageLayout = vk::ImageLayout::eGeneral,
        },
        vk::DescriptorImageInfo{
            .imageView = *depth.view,
            .imageLayout = vk::ImageLayout::eGeneral,
        },
    };
    std::array<vk::WriteDescriptorSet, 4> writes;
    for (u32 i = 0; i < writes.size(); ++i) {
        writes[i] = {
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType =
                i < 2 ? vk::DescriptorType::eSampledImage : vk::DescriptorType::eStorageImage,
            .pImageInfo = &infos[i],
        };
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *inputs_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *inputs_layout, 0, writes);
    cmdbuf.pushConstants(*inputs_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(values),
                         &values);
    cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);

    Barrier(vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal, images);
    has_inputs = true;
    has_guides = false;
}

void Upscaler::KeepGuides(const std::array<vk::Image, 3>& images, vk::Extent2D size) {
    if (!has_inputs || !Reconstructs() || size != render_size) {
        return;
    }
    constexpr std::array names{"Diffuse color guide", "Specular color guide", "Normal guide"};
    std::array<vk::Image, 3> copies;
    for (std::size_t i = 0; i < guides.size(); ++i) {
        Reserve(guides[i], vk::Format::eR16G16B16A16Sfloat, size, names[i]);
        copies[i] = guides[i].image.image;
    }
    using Layout = vk::ImageLayout;
    scheduler.EndRendering();
    Barrier(Layout::eGeneral, Layout::eTransferSrcOptimal, images);
    Barrier(Layout::eUndefined, Layout::eTransferDstOptimal, copies);
    for (std::size_t i = 0; i < guides.size(); ++i) {
        Copy(images[i], copies[i], size);
    }
    Barrier(Layout::eTransferSrcOptimal, Layout::eGeneral, images);
    Barrier(Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal, copies);
    has_guides = true;
}

vk::ImageView Upscaler::Upscale(const UpscalerImage& scene, vk::Format view_format,
                                vk::Extent2D output_size) {
    if (!has_inputs || scene.size != render_size) {
        // A menu or a loading screen, with nothing to continue from afterwards.
        reset = true;
        return {};
    }
    has_inputs = false;

    // The game takes the image for the scene out of a pool, and some of those are sRGB. The upscaler
    // works on the values as they are stored, and the game reads the result as it read the scene.
    const vk::Format format = WithoutSrgb(view_format);
    Reserve(color, format, render_size, "Upscaler color");
    Reserve(output, format, output_size, "Upscaler output");
    const bool is_part = output.size != output_size;
    if (is_part && (enlarged.size != output_size || enlarged.format != format)) {
        scheduler.Finish();
        enlarged = CreateImage(format, output_size, "Enlarged scene");
    }
    if (scene.format != last_scene_format) {
        last_scene_format = scene.format;
        LOG_INFO(Render_Vulkan, "The scene is in a {} image and read as {}",
                 vk::to_string(scene.format), vk::to_string(view_format));
    }
    using Light = UpscalerBackend::Light;
    const auto& settings = GetSettings();
    const Light light_now = Reconstructs() ? Light::Noisy
                            : settings.ray_tracing && settings.path_tracing != Settings::RaysOff
                                ? Light::Flickering
                                : Light::Calm;
    if (std::exchange(light, light_now) != light_now) {
        ready = false;
    }
    if (!ready || last_output_size != output_size) {
        last_output_size = output_size;
        scheduler.Finish();
        reset = true;
        ready = backend->Resize(scheduler.CommandBuffer(), render_size, output_size, light);
        if (!ready) {
            LOG_ERROR(Render_Vulkan, "The upscaler does not work from {}x{} to {}x{}",
                      render_size.width, render_size.height, output_size.width, output_size.height);
            backend.reset();
            if (choice != Settings::UpscalerFsr) {
                backend = CreateFsr(instance);
            }
            return {};
        }
        LOG_INFO(Render_Vulkan, "Upscaling from {}x{} to {}x{}", render_size.width,
                 render_size.height, output_size.width, output_size.height);
    }

    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - last_time).count();
    last_time = now;

    using Layout = vk::ImageLayout;
    scheduler.EndRendering();
    const std::array scenes{scene.image};
    const std::array colors{color.image.image};
    Barrier(Layout::eShaderReadOnlyOptimal, Layout::eTransferSrcOptimal, scenes);
    Barrier(Layout::eUndefined, Layout::eTransferDstOptimal, colors);
    Copy(scene.image, color.image.image, render_size);
    Barrier(Layout::eTransferSrcOptimal, Layout::eShaderReadOnlyOptimal, scenes);
    Barrier(Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal, colors);

    const std::array images{output.image.image};
    Barrier(Layout::eUndefined, Layout::eGeneral, images);
    const bool uses_guides = has_guides && light == Light::Noisy;
    reset |= uses_guides != had_guides; // Each has a memory of its own.
    had_guides = uses_guides;
    std::array<vk::Image, 1> linear_colors;
    std::array<vk::Image, 1> linear_outputs;
    if (uses_guides) {
        Reserve(linear_color, SceneFormat, render_size, "Upscaler linear color");
        Reserve(linear_output, SceneFormat, output_size, "Upscaler linear output");
        linear_colors = {linear_color.image.image};
        linear_outputs = {linear_output.image.image};
        Barrier(Layout::eUndefined, Layout::eGeneral, linear_colors);
        Barrier(Layout::eUndefined, Layout::eGeneral, linear_outputs);
        ConvertColor(*color.view, *linear_color.view, render_size, false);
        Barrier(Layout::eGeneral, Layout::eShaderReadOnlyOptimal, linear_colors);
    }
    const UpscalerGuides frame_guides{
        .diffuse_albedo = guides[0],
        .specular_albedo = guides[1],
        .normal_roughness = guides[2],
    };
    const bool done = backend->Evaluate(scheduler.CommandBuffer(),
                                        {
                                            .color = uses_guides ? linear_color : color,
                                            .depth = depth,
                                            .motion = motion,
                                            .output = uses_guides ? linear_output : output,
                                            .render_size = render_size,
                                            .output_size = output_size,
                                            .jitter = jitter,
                                            .seconds = std::clamp(seconds, 0.001f, 0.1f),
                                            .near_plane = near_plane,
                                            .far_plane = far_plane,
                                            .reset = reset,
                                            .guides = uses_guides ? &frame_guides : nullptr,
                                        });
    if (uses_guides) {
        Barrier(Layout::eGeneral, Layout::eShaderReadOnlyOptimal, linear_outputs);
        ConvertColor(*linear_output.view, *output.view, output_size, true);
    }
    if (is_part) {
        // The game stretches whatever it gets over the whole screen, so it gets the part alone.
        const std::array parts{enlarged.image.image};
        Barrier(Layout::eGeneral, Layout::eTransferSrcOptimal, images);
        Barrier(Layout::eUndefined, Layout::eTransferDstOptimal, parts);
        Copy(output.image.image, enlarged.image.image, output_size);
        Barrier(Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal, parts);
    } else {
        Barrier(Layout::eGeneral, Layout::eShaderReadOnlyOptimal, images);
    }
    scheduler.GetDynamicState().Invalidate();
    reset = false;
    if (!done) {
        return {};
    }
    return ReadView(is_part ? enlarged : output, view_format);
}

} // namespace Port
