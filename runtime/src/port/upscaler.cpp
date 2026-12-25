// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstring>

#include "common/assert.h"
#include "common/logging/log.h"
#include "port/settings.h"
#include "port/upscaler.h"
#include "video_core/host_shaders/copy_color_frag.h"
#include "video_core/host_shaders/fs_tri_vert.h"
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
    if (choice != wanted) {
        choice = wanted;
        scheduler.Finish();
        backend.reset();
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
    OwnImage result;
    result.format = format;
    result.size = size;
    result.image = VideoCore::UniqueImage(device, instance.GetAllocator());
    result.image.Create({
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent{size.width, size.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage |
                 vk::ImageUsageFlagBits::eTransferSrc,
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
    if (motion.size != size) {
        scheduler.Finish();
        motion = CreateImage(vk::Format::eR16G16Sfloat, size, "Upscaler motion");
        depth = CreateImage(vk::Format::eR32Sfloat, size, "Upscaler depth");
        ready = false;
        reset = true;
    }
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
}

vk::ImageView Upscaler::Upscale(const UpscalerImage& color, vk::Extent2D output_size) {
    if (!has_inputs || color.size != motion.size) {
        // A menu or a loading screen, with nothing to continue from afterwards.
        reset = true;
        return {};
    }
    has_inputs = false;

    if (output.size != output_size || output.format != color.format) {
        scheduler.Finish();
        output = CreateImage(color.format, output_size, "Upscaler output");
        ready = false;
    }
    if (!ready) {
        scheduler.Finish();
        reset = true;
        ready = backend->Resize(scheduler.CommandBuffer(), motion.size, output_size);
        if (!ready) {
            LOG_ERROR(Render_Vulkan, "The upscaler does not work from {}x{} to {}x{}",
                      motion.size.width, motion.size.height, output_size.width, output_size.height);
            backend.reset();
            if (choice != Settings::UpscalerFsr) {
                backend = CreateFsr(instance);
            }
            return {};
        }
        LOG_INFO(Render_Vulkan, "Upscaling from {}x{} to {}x{}", motion.size.width,
                 motion.size.height, output_size.width, output_size.height);
    }

    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - last_time).count();
    last_time = now;

    scheduler.EndRendering();
    const std::array images{output.image.image};
    Barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral, images);
    const bool done = backend->Evaluate(scheduler.CommandBuffer(),
                                        {
                                            .color = color,
                                            .depth = depth,
                                            .motion = motion,
                                            .output = output,
                                            .jitter = jitter,
                                            .seconds = std::clamp(seconds, 0.001f, 0.1f),
                                            .near_plane = near_plane,
                                            .far_plane = far_plane,
                                            .reset = reset,
                                        });
    Barrier(vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal, images);
    scheduler.GetDynamicState().Invalidate();
    reset = false;
    return done ? *output.view : vk::ImageView{};
}

} // namespace Port
