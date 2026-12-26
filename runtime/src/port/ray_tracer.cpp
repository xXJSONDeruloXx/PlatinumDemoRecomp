// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

#include "common/assert.h"
#include "common/logging/log.h"
#include "port/ray_tracer.h"
#include "port/settings.h"
#include "video_core/host_shaders/ray_tracing_add_comp.h"
#include "video_core/host_shaders/ray_tracing_guides_comp.h"
#include "video_core/host_shaders/ray_tracing_lamps_comp.h"
#include "video_core/host_shaders/ray_tracing_learn_comp.h"
#include "video_core/host_shaders/ray_tracing_place_comp.h"
#include "video_core/host_shaders/ray_tracing_mirrors_comp.h"
#include "video_core/host_shaders/ray_tracing_reflect_comp.h"
#include "video_core/host_shaders/ray_tracing_spatial_comp.h"
#include "video_core/host_shaders/ray_tracing_temporal_comp.h"
#include "video_core/host_shaders/ray_tracing_trace_comp.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

#include <vk_mem_alloc.h>

namespace Port {

namespace {

using VideoCore::MemoryType;
using Vulkan::Check;
using BufferUsage = vk::BufferUsageFlagBits;

constexpr u32 VertexSize = 16;
constexpr u32 GeometryWords = 5; ///< In the list of meshes, for every geometry.
constexpr u32 ObjectWords = 3;
constexpr u32 FirstCapacity = 3 * 256 * 1024;
constexpr u32 LastCapacity = 3 * 8 * 1024 * 1024;
constexpr u32 MaxColors = 8 * 1024 * 1024;
constexpr u32 NumColorKinds = 3; ///< As lit, of the material, and what glows.
constexpr u32 NumCells = 256 * 1024;
constexpr u32 LightWords = 16; ///< In front of the colors.
constexpr u32 ColorWords = LightWords + NumColorKinds * MaxColors + 2 * NumCells;
constexpr u32 MaxMeshList = 64 * 1024;
constexpr u32 MaxLamps = 512;
constexpr u32 NumBindings = 25;

constexpr u32 MaxObjects = 1000; ///< What isn't in the shadow map. All fit in one buffer update.
constexpr u32 MaxObjectVertices = 3 * 3 * 1024 * 1024;
constexpr u32 MaxVerticesPerObject = 3 * 512 * 1024;
constexpr u32 MaxNewObjects = 8; ///< In a frame.
constexpr u32 FramesUntilKept = 20;

/// Columns after one another, as in GLSL.
using Matrix = std::array<double, 16>;

struct alignas(16) Constants {
    std::array<float, 16> to_world;
    std::array<float, 16> to_previous;
    std::array<float, 16> to_shadow;
    std::array<std::array<float, 4>, 4> cascades;
    std::array<float, 4> cascade_depth_scale;
    std::array<float, 4> sun;
    std::array<float, 4> viewport;
    std::array<float, 4> eye;
    std::array<float, 4> previous_eye;
    std::array<float, 4> view_depth;
    std::array<float, 4> fade;
    std::array<s32, 4> size;
    std::array<s32, 4> counts;
    std::array<float, 4> occlusion;
    std::array<float, 16> to_screen;
    std::array<s32, 4> path;
    std::array<float, 4> sky;
};

struct Step {
    s32 stride;
    s32 is_last;
    float far_distance;
    s32 num_rays;
};

/// What PLACE gets in place of a step.
struct Place {
    std::array<float, 12> to_world;
    u32 num_positions;
};

constexpr vk::DescriptorType BindingType(u32 binding) {
    switch (binding) {
    case 0:
        return vk::DescriptorType::eAccelerationStructureKHR;
    case 5:
        return vk::DescriptorType::eUniformBuffer;
    case 11:
    case 12:
    case 19:
        return vk::DescriptorType::eStorageBuffer;
    case 23:
        return vk::DescriptorType::eCombinedImageSampler;
    default:
        return (binding >= 6 && binding <= 10) || (binding >= 16 && binding <= 18) || binding == 24
                   ? vk::DescriptorType::eStorageImage
                   : vk::DescriptorType::eSampledImage;
    }
}

// Where the constants of the game's shadow pass hold what is needed here.
constexpr std::size_t FadeConstant = 16;
constexpr std::size_t FarValueConstant = 20;
constexpr std::size_t DepthScaleConstant = 28; ///< Of the second cascade and those after it.
constexpr std::size_t CascadeConstant = 32;    ///< Offset and scale, likewise.
constexpr std::size_t ViewDepthConstant = 44;
constexpr std::size_t ToViewDepthConstant = 48; ///< What the inverse projection does with depth.

std::optional<Matrix> Invert(const Matrix& m) {
    std::array<std::array<double, 8>, 4> rows{};
    for (std::size_t r = 0; r < 4; ++r) {
        for (std::size_t c = 0; c < 4; ++c) {
            rows[r][c] = m[c * 4 + r];
        }
        rows[r][4 + r] = 1.0;
    }
    for (std::size_t c = 0; c < 4; ++c) {
        std::size_t best = c;
        for (std::size_t r = c + 1; r < 4; ++r) {
            if (std::abs(rows[r][c]) > std::abs(rows[best][c])) {
                best = r;
            }
        }
        if (!(std::abs(rows[best][c]) > 1e-30)) {
            return {};
        }
        std::swap(rows[c], rows[best]);
        const double scale = 1.0 / rows[c][c];
        for (double& value : rows[c]) {
            value *= scale;
        }
        for (std::size_t r = 0; r < 4; ++r) {
            if (r != c) {
                const double factor = rows[r][c];
                for (std::size_t i = 0; i < 8; ++i) {
                    rows[r][i] -= factor * rows[c][i];
                }
            }
        }
    }
    Matrix result;
    for (std::size_t r = 0; r < 4; ++r) {
        for (std::size_t c = 0; c < 4; ++c) {
            result[c * 4 + r] = rows[r][4 + c];
        }
    }
    return result;
}

/// The transform that does b first and then a.
Matrix Multiply(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (std::size_t c = 0; c < 4; ++c) {
        for (std::size_t r = 0; r < 4; ++r) {
            for (std::size_t i = 0; i < 4; ++i) {
                result[c * 4 + r] += a[i * 4 + r] * b[c * 4 + i];
            }
        }
    }
    return result;
}

Matrix ToMatrix(std::span<const float, 16> values) {
    Matrix result;
    std::ranges::copy(values, result.begin());
    return result;
}

u64 Hash(std::span<const u8> bytes, u64 hash = 0xcbf29ce484222325) {
    for (const u8 byte : bytes) {
        hash = (hash ^ byte) * 0x100000001b3;
    }
    return hash;
}

/// Of the first and the last indices.
u64 Fingerprint(VAddr address, u32 size) {
    const auto* bytes = std::bit_cast<const u8*>(address);
    const u32 part = std::min<u32>(size, 64);
    return Hash({bytes + size - part, part}, Hash({bytes, part}));
}

/// From the world to the texture of the first cascade.
Matrix ToShadow(const RayTracer::GameConstants& game) {
    Matrix result = ToMatrix(std::span{game.pixel}.first<16>());
    for (std::size_t c = 0; c < 4; ++c) {
        result[c * 4 + 3] = c == 3 ? 1.0 : 0.0;
    }
    return Multiply(result, ToMatrix(game.to_view));
}

vk::WriteDescriptorSet WriteImage(u32 binding, const vk::DescriptorImageInfo& info) {
    return {
        .dstBinding = binding,
        .descriptorCount = 1,
        .descriptorType = BindingType(binding),
        .pImageInfo = &info,
    };
}

/// Makes the vertex shader write its position into a buffer. Returns nothing when it can't.
std::vector<u32> WithTransformFeedback(const std::vector<u32>& code) {
    constexpr u32 OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpDecorate = 71;
    constexpr u32 BuiltIn = 11, Offset = 35, XfbBuffer = 36, XfbStride = 37;
    constexpr u32 TransformFeedbackCapability = 53, XfbMode = 11, Position = 0;
    constexpr std::size_t HeaderSize = 5;

    std::vector<u32> result(code.begin(), code.begin() + std::min(code.size(), HeaderSize));
    bool has_capability = false;
    bool has_position = false;
    u32 entry_point = 0;
    for (std::size_t i = HeaderSize; i < code.size();) {
        const u32 length = code[i] >> 16;
        const u32 opcode = code[i] & 0xffff;
        if (length == 0 || i + length > code.size()) {
            return {};
        }
        if (opcode == OpCapability && !has_capability) {
            result.insert(result.end(), {2u << 16 | OpCapability, TransformFeedbackCapability});
            has_capability = true;
        }
        if (opcode == OpEntryPoint) {
            entry_point = code[i + 2];
        }
        result.insert(result.end(), code.begin() + i, code.begin() + i + length);
        if (opcode == OpEntryPoint) {
            // Execution modes may come in any order after the entry points, of which there is one.
            result.insert(result.end(), {3u << 16 | OpExecutionMode, entry_point, XfbMode});
        }
        if (opcode == OpDecorate && length == 4 && code[i + 2] == BuiltIn &&
            code[i + 3] == Position) {
            const u32 variable = code[i + 1];
            result.insert(result.end(), {4u << 16 | OpDecorate, variable, Offset, 0});
            result.insert(result.end(), {4u << 16 | OpDecorate, variable, XfbBuffer, 0});
            result.insert(result.end(), {4u << 16 | OpDecorate, variable, XfbStride, VertexSize});
            has_position = true;
        }
        i += length;
    }
    return has_position && entry_point ? result : std::vector<u32>{};
}

} // namespace

RayTracer::RayTracer(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {}

RayTracer::~RayTracer() = default;

bool RayTracer::TracesPaths() const {
    return GetSettings().path_tracing != Settings::RaysOff;
}

bool RayTracer::TracesShadows() const {
    return GetSettings().ray_traced_shadows != Settings::RaysOff || TracesPaths();
}

bool RayTracer::TracesOcclusion() const {
    return GetSettings().ray_traced_occlusion != Settings::RaysOff || TracesBounces();
}

bool RayTracer::TracesReflections() const {
    return GetSettings().ray_traced_reflections != Settings::RaysOff || TracesPaths();
}

bool RayTracer::TracesBounces() const {
    return GetSettings().ray_traced_bounces != Settings::RaysOff || TracesPaths();
}

bool RayTracer::IsEnabled() const {
    return GetSettings().ray_tracing &&
           (TracesShadows() || TracesOcclusion() || TracesReflections() || TracesBounces()) &&
           instance.IsRayTracingSupported() && instance.IsVertexInputDynamicState();
}

VideoCore::UniqueBuffer RayTracer::MakeBuffer(vk::DeviceSize size, vk::BufferUsageFlags usage,
                                              MemoryType type, void** mapped) {
    VideoCore::UniqueBuffer buffer{instance.GetDevice(), instance.GetAllocator()};
    vk::BufferCreateInfo info{
        .size = size,
        .usage = usage,
    };
    VmaAllocationInfo allocation{};
    buffer.Create(info, type, &allocation);
    if (mapped) {
        *mapped = allocation.pMappedData;
    }
    return buffer;
}

/// Keeps an object until the GPU is done with it.
template <typename T>
void RayTracer::Release(T&& object) {
    scheduler.DeferOperation([kept = std::make_shared<std::decay_t<T>>(std::move(object))] {});
}

void RayTracer::CreatePipelines() {
    const auto device = instance.GetDevice();
    std::array<vk::DescriptorSetLayoutBinding, NumBindings> bindings;
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {
            .binding = i,
            .descriptorType = BindingType(i),
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        };
    }
    set_layout = Check<"create ray tracing set layout">(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    }));
    const vk::PushConstantRange step{
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .size = std::max(sizeof(Step), sizeof(Place)),
    };
    layout = Check<"create ray tracing layout">(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &step,
    }));
    const auto create = [&](std::span<const u32> code) {
        const auto module = Vulkan::CompileSPV(code, device);
        auto pipeline =
            Check<"create ray tracing pipeline">(device.createComputePipelineUnique(
                {}, {
                        .stage{
                            .stage = vk::ShaderStageFlagBits::eCompute,
                            .module = module,
                            .pName = "main",
                        },
                        .layout = *layout,
                    }));
        device.destroyShaderModule(module);
        return pipeline;
    };
    trace_pipeline = create(RAY_TRACING_TRACE_COMP);
    temporal_pipeline = create(RAY_TRACING_TEMPORAL_COMP);
    spatial_pipeline = create(RAY_TRACING_SPATIAL_COMP);
    learn_pipeline = create(RAY_TRACING_LEARN_COMP);
    reflect_pipeline = create(RAY_TRACING_REFLECT_COMP);
    mirrors_pipeline = create(RAY_TRACING_MIRRORS_COMP);
    add_pipeline = create(RAY_TRACING_ADD_COMP);
    lamps_pipeline = create(RAY_TRACING_LAMPS_COMP);
    place_pipeline = create(RAY_TRACING_PLACE_COMP);
    guides_pipeline = create(RAY_TRACING_GUIDES_COMP);

    mesh_lists = MakeBuffer(MaxMeshList * sizeof(u32),
                            BufferUsage::eTransferDst | BufferUsage::eStorageBuffer,
                            MemoryType::DeviceLocal);
    colors = MakeBuffer(vk::DeviceSize{ColorWords} * sizeof(u32),
                        BufferUsage::eTransferDst | BufferUsage::eStorageBuffer,
                        MemoryType::DeviceLocal);
    scheduler.CommandBuffer().fillBuffer(colors->buffer, 0, vk::WholeSize, 0);
    num_colors = 1;
    sampler = Check<"create ray tracing sampler">(device.createSamplerUnique({
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .maxLod = vk::LodClampNone,
    }));
    lamps_buffer = MakeBuffer(MaxLamps * sizeof(Lamp),
                              BufferUsage::eTransferDst | BufferUsage::eStorageBuffer,
                              MemoryType::DeviceLocal);

    counters = MakeBuffer(sizeof(u32) * MaxCascades,
                          BufferUsage::eTransformFeedbackCounterBufferEXT |
                              BufferUsage::eTransferSrc | BufferUsage::eTransferDst,
                          MemoryType::DeviceLocal);
    scheduler.CommandBuffer().fillBuffer(counters->buffer, 0, vk::WholeSize, 0);
    void* mapped{};
    read_counters = MakeBuffer(sizeof(u32) * MaxCascades, BufferUsage::eTransferDst,
                               MemoryType::HostCached, &mapped);
    std::memset(mapped, 0, sizeof(u32) * MaxCascades);
    counted = static_cast<const u32*>(mapped);
    instances = MakeBuffer(sizeof(vk::AccelerationStructureInstanceKHR) *
                               (MaxCascades + MaxObjects),
                           BufferUsage::eTransferDst | BufferUsage::eShaderDeviceAddress |
                               BufferUsage::eAccelerationStructureBuildInputReadOnlyKHR,
                           MemoryType::DeviceLocal);
    constants_buffer =
        MakeBuffer(sizeof(Constants), BufferUsage::eTransferDst | BufferUsage::eUniformBuffer,
                   MemoryType::DeviceLocal);
}

void RayTracer::CreateImage(OwnImage& own, vk::Extent2D extent, vk::Format format,
                            const char* name) {
    if (own.image.image) {
        Release(std::move(own));
    }
    const auto device = instance.GetDevice();
    own.image = VideoCore::UniqueImage(device, instance.GetAllocator());
    own.image.Create({
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent{extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    Vulkan::SetObjectName(device, own.image.image, name);
    constexpr vk::ImageSubresourceRange whole{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    own.view = Check<"create ray tracing image view">(device.createImageViewUnique({
        .image = own.image.image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = whole,
    }));
    const vk::ImageMemoryBarrier2 barrier{
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = own.image.image,
        .subresourceRange = whole,
    };
    scheduler.CommandBuffer().pipelineBarrier2({
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    });
}

void RayTracer::CreateImages(vk::Extent2D size_, bool has_bounces_) {
    size = size_;
    has_bounces = has_bounces_;
    starts_over = true;
    has_raw = false;
    constexpr auto format = vk::Format::eR16G16B16A16Sfloat;
    const vk::Extent2D bounces_size = has_bounces ? size : vk::Extent2D{1, 1};
    for (auto& signal : history) {
        CreateImage(signal.main, size, format, "Ray tracing history");
        CreateImage(signal.bounces, bounces_size, format, "Bounced light history");
    }
    for (auto& signal : work) {
        CreateImage(signal.main, size, format, "Ray tracing work");
        CreateImage(signal.bounces, bounces_size, format, "Bounced light work");
    }
    CreateImage(lit_image, size, format, "Picture with traced light");
    CreateImage(sun_image, size, vk::Format::eR8Unorm, "Traced sun shadow");
    CreateImage(occlusion_image, size, vk::Format::eR8Unorm, "Traced occlusion");
}

void RayTracer::Barrier() {
    const vk::MemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
    };
    scheduler.CommandBuffer().pipelineBarrier2({
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &barrier,
    });
}

vk::Pipeline RayTracer::CapturePipeline(const Vulkan::GraphicsPipeline& pipeline,
                                        const LoadCode& load_code) {
    const auto [it, is_new] = capture_pipelines.try_emplace(&pipeline);
    if (is_new) {
        const auto code = WithTransformFeedback(load_code());
        if (code.empty()) {
            LOG_WARNING(Render_Vulkan, "Rays will miss what vertex shader {:#x} draws",
                        pipeline.GetStage(Shader::SwStage::Vertex).pgm_hash);
        } else {
            const auto module = Vulkan::CompileSPV(code, instance.GetDevice());
            it->second = pipeline.MakeCapturePipeline(module);
            instance.GetDevice().destroyShaderModule(module);
        }
    }
    return *it->second;
}

void RayTracer::StartShadowMap(VAddr map, u32 cascade) {
    if (map != shadow_map) {
        const bool is_sure = shadow_map != 0 && (shadow_map == sun_map || num_started > 1);
        if (cascade != 0 || is_sure) {
            return;
        }
        DropShadowMap();
        shadow_map = map;
    }
    StartCascade(cascade);
    num_started = cascade + 1;
}

void RayTracer::DropShadowMap() {
    for (u32 i = 0; i < MaxCascades; ++i) {
        StartCascade(i);
    }
    casters.clear();
    shadow_map = 0;
    num_started = 0;
}

void RayTracer::StartCascade(u32 cascade) {
    if (cascade < MaxCascades) {
        for (auto& meshes : cascades[cascade].meshes) {
            meshes.clear();
        }
        cascades[cascade].vertices[Solid].used = 0;
        cascades[cascade].vertices[WithHoles].used = 0;
        cascades[cascade].has_camera = false;
        cascades[cascade].is_drawn = false;
        cascades[cascade].has_old_indirect |= cascades[cascade].has_indirect;
        cascades[cascade].has_indirect = false;
    }
}

void RayTracer::SetCamera(u32 cascade, const std::array<float, 32>& camera) {
    const auto to_world = Invert(Multiply(ToMatrix(std::span{camera}.first<16>()),
                                          ToMatrix(std::span{camera}.last<16>())));
    if (cascade >= MaxCascades || !to_world) {
        return;
    }
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 4; ++c) {
            cascades[cascade].to_world[r * 4 + c] = static_cast<float>((*to_world)[c * 4 + r]);
        }
    }
    cascades[cascade].has_camera = true;
}

void RayTracer::Record(vk::Pipeline capture, Vertices& vertices, vk::DeviceSize offset,
                       bool is_indirect, bool resumes, u32 cascade, const Draw& draw) {
    const auto cmdbuf = scheduler.CommandBuffer();
    const vk::Buffer buffer = vertices.buffer->buffer;
    const vk::DeviceSize room = vk::DeviceSize{vertices.capacity} * VertexSize - offset;
    const vk::Buffer counter = counters->buffer;
    const vk::DeviceSize counter_offset = cascade * sizeof(u32);
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, capture);
    cmdbuf.setRasterizerDiscardEnable(true);
    cmdbuf.bindTransformFeedbackBuffersEXT(0, buffer, offset, room);
    if (resumes) {
        cmdbuf.beginTransformFeedbackEXT(0, counter, counter_offset);
    } else {
        cmdbuf.beginTransformFeedbackEXT(0, {}, {});
    }
    draw(cmdbuf);
    if (is_indirect) {
        cmdbuf.endTransformFeedbackEXT(0, counter, counter_offset);
    } else {
        cmdbuf.endTransformFeedbackEXT(0, {}, {});
    }
    cmdbuf.setRasterizerDiscardEnable(false);
}

/// Returns where the colors of a mesh are.
u32 RayTracer::FindColors(u64 mesh, u32 num_triangles) {
    const u32 needed = num_triangles + 1; // The first one is for all of it.
    if (mesh == 0 || needed >= MaxColors) {
        return 0;
    }
    const auto [it, is_new] = mesh_colors.try_emplace(mesh, num_colors);
    if (is_new) {
        num_colors += needed;
    }
    return it->second;
}

void RayTracer::Capture(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code,
                        u32 cascade, bool has_holes, u32 num_vertices, u64 mesh,
                        const Viewport& viewport, const Draw& draw) {
    if (cascade >= MaxCascades || num_vertices == 0) {
        return;
    }
    const auto capture = CapturePipeline(pipeline, load_code);
    if (!capture) {
        return;
    }
    casters.insert(mesh);
    cascades[cascade].viewport = viewport;
    cascades[cascade].is_drawn = true;
    const Kind kind = has_holes ? WithHoles : Solid;
    auto& vertices = cascades[cascade].vertices[kind];
    const u32 first = vertices.used;
    vertices.used += num_vertices;
    if (vertices.used <= vertices.capacity) {
        cascades[cascade].meshes[kind].push_back(
            {.first_triangle = first / 3, .colors = FindColors(mesh, num_vertices / 3)});
        Record(capture, vertices, vk::DeviceSize{first} * VertexSize, false, false, cascade, draw);
    }
}

void RayTracer::BeforeIndirect(u32 cascade) {
    scheduler.EndRendering();
    if (cascade < MaxCascades && std::exchange(cascades[cascade].has_old_indirect, false)) {
        Barrier();
        scheduler.CommandBuffer().fillBuffer(cascades[cascade].vertices[Indirect].buffer->buffer, 0,
                                             vk::WholeSize, 0xffffffff);
    }
    Barrier();
}

void RayTracer::CaptureIndirect(const Vulkan::GraphicsPipeline& pipeline,
                                const LoadCode& load_code, u32 cascade, const Viewport& viewport,
                                const Draw& draw) {
    if (cascade >= MaxCascades || !cascades[cascade].vertices[Indirect].buffer) {
        return;
    }
    const auto capture = CapturePipeline(pipeline, load_code);
    if (!capture) {
        return;
    }
    auto& target = cascades[cascade];
    target.viewport = viewport;
    target.is_drawn = true;
    Record(capture, target.vertices[Indirect], 0, true, target.has_indirect, cascade, draw);
    target.has_indirect = true;
}

void RayTracer::Remove(Object&& object) {
    num_object_vertices -= object.num_vertices;
    if (object.positions) {
        forgotten.push_back(std::move(object));
    }
}

void RayTracer::See(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code,
                    const SeenObject& seen, const Draw& draw) {
    if (!(TracesReflections() || TracesBounces()) || !place_pipeline || seen.num_vertices < 3 ||
        seen.num_vertices > MaxVerticesPerObject || previous_casters.contains(seen.mesh)) {
        return;
    }
    const auto& place = seen.placement;
    const u64 key = Hash({reinterpret_cast<const u8*>(place.data()), sizeof(place)}, seen.mesh);
    auto& object = objects[key];
    if (object.last_seen != frame || object.times_seen == 0) {
        object.last_seen = frame;
        ++object.times_seen;
    }
    if (object.num_vertices != 0 || object.times_seen < FramesUntilKept ||
        new_objects.size() >= MaxNewObjects ||
        num_object_vertices + seen.num_vertices > MaxObjectVertices) {
        return;
    }

    // Where x, y and w on the screen come from. Its z has no use, as it hardly changes far away.
    const auto to_screen = Multiply(ToMatrix(std::span{seen.camera}.first<16>()),
                                    ToMatrix(std::span{seen.camera}.last<16>()));
    Matrix parts;
    for (std::size_t c = 0; c < 4; ++c) {
        parts[c * 4] = to_screen[c * 4];
        parts[c * 4 + 1] = to_screen[c * 4 + 1];
        parts[c * 4 + 2] = to_screen[c * 4 + 3];
        parts[c * 4 + 3] = c == 3 ? 1.0 : 0.0;
    }
    const auto to_world = Invert(parts);
    const auto capture = to_world ? CapturePipeline(pipeline, load_code) : vk::Pipeline{};
    if (!capture) {
        object.times_seen = 0;
        return;
    }
    object.mesh = seen.mesh;
    object.colors_key = key;
    object.indices = seen.indices;
    object.size_of_indices = seen.size_of_indices;
    object.fingerprint = Fingerprint(seen.indices, seen.size_of_indices);
    object.place = {place[12], place[13], place[14]};
    object.num_vertices = seen.num_vertices;
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 4; ++c) {
            object.to_world[r * 4 + c] = static_cast<float>((*to_world)[c * 4 + r]);
        }
    }
    num_object_vertices += seen.num_vertices;
    new_objects.push_back({object.mesh, object.place});

    Vertices vertices{
        .buffer = MakeBuffer(vk::DeviceSize{seen.num_vertices} * VertexSize,
                             BufferUsage::eTransformFeedbackBufferEXT |
                                 BufferUsage::eStorageBuffer | BufferUsage::eShaderDeviceAddress |
                                 BufferUsage::eAccelerationStructureBuildInputReadOnlyKHR,
                             MemoryType::DeviceLocal),
        .capacity = seen.num_vertices,
    };
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.beginRendering({.renderArea{.extent{1, 1}}, .layerCount = 1});
    Record(capture, vertices, 0, false, false, 0, draw);
    cmdbuf.endRendering();
    object.positions = std::move(vertices.buffer);
}

void RayTracer::UnmapMemory(VAddr address, u64 size) {
    std::erase_if(objects, [&](auto& entry) {
        auto& object = entry.second;
        const bool is_gone = object.num_vertices != 0 && object.indices < address + size &&
                             address < object.indices + object.size_of_indices;
        if (is_gone) {
            Remove(std::move(object));
        }
        return is_gone;
    });
}

/// Forgets what has moved, what the game has replaced, and what only was there for a moment.
void RayTracer::ForgetObjects() {
    // An object that has moved is a new one. The old one is near it, and no longer drawn.
    const auto has_moved = [&](const Object& object) {
        return object.last_seen != frame &&
               std::ranges::any_of(new_objects, [&](const NewObject& other) {
                   return other.mesh == object.mesh &&
                          std::hypot(other.place[0] - object.place[0],
                                     other.place[1] - object.place[1],
                                     other.place[2] - object.place[2]) < 3.0f;
               });
    };
    for (auto it = objects.begin(); it != objects.end();) {
        auto& object = it->second;
        const bool is_kept = object.num_vertices != 0;
        // A look at all of the memory in each frame would take longer than it's worth.
        const bool is_replaced =
            is_kept && it->first % 16 == frame % 16 &&
            Fingerprint(object.indices, object.size_of_indices) != object.fingerprint;
        const bool is_gone = is_kept
                                 ? is_replaced || has_moved(object)
                                 : object.last_seen + 2 < frame;
        if (is_gone) {
            Remove(std::move(object));
            it = objects.erase(it);
        } else {
            ++it;
        }
    }
    new_objects.clear();

    // Makes room in time, with what the game hasn't drawn for longest.
    const auto num_kept = std::ranges::count_if(
        objects, [](const auto& entry) { return entry.second.num_vertices != 0; });
    if (num_object_vertices > MaxObjectVertices / 4 * 3 || num_kept > MaxObjects / 4 * 3) {
        const auto rank = [](const auto& entry) {
            return entry.second.num_vertices != 0 ? entry.second.last_seen : ~0u;
        };
        const auto oldest = std::ranges::min_element(objects, {}, rank);
        if (rank(*oldest) + 60 < frame) {
            Remove(std::move(oldest->second));
            objects.erase(oldest);
        }
    }
}

/// Makes structures of the objects that are new in this frame.
void RayTracer::BuildObjects() {
    const auto cmdbuf = scheduler.CommandBuffer();
    bool has_new = false;
    for (auto& [key, object] : objects) {
        if (!object.positions || object.structure.handle) {
            continue;
        }
        const vk::DescriptorBufferInfo buffer{
            .buffer = object.positions->buffer,
            .range = vk::WholeSize,
        };
        const vk::WriteDescriptorSet write{
            .dstBinding = 12,
            .descriptorCount = 1,
            .descriptorType = BindingType(12),
            .pBufferInfo = &buffer,
        };
        const Place place{.to_world = object.to_world, .num_positions = object.num_vertices};
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *place_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, write);
        cmdbuf.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(place), &place);
        cmdbuf.dispatch((object.num_vertices + 63) / 64, 1, 1);
        has_new = true;
    }
    if (!has_new) {
        return;
    }
    Barrier();
    for (auto& [key, object] : objects) {
        if (!object.positions || object.structure.handle) {
            continue;
        }
        const vk::AccelerationStructureGeometryKHR geometry{
            .geometryType = vk::GeometryTypeKHR::eTriangles,
            .geometry{.triangles{
                .vertexFormat = vk::Format::eR32G32B32Sfloat,
                .vertexData{.deviceAddress = object.positions->bda_addr},
                .vertexStride = VertexSize,
                .maxVertex = object.num_vertices - 1,
                .indexType = vk::IndexType::eNoneKHR,
            }},
            .flags = vk::GeometryFlagBitsKHR::eOpaque,
        };
        const vk::AccelerationStructureBuildRangeInfoKHR range{
            .primitiveCount = object.num_vertices / 3,
        };
        Build(object.structure, vk::AccelerationStructureTypeKHR::eBottomLevel,
              std::span{&geometry, 1}, std::span{&range, 1});
        Release(std::move(*object.structure.scratch));
        object.structure.scratch.reset();
    }
}

void RayTracer::Build(Structure& structure, vk::AccelerationStructureTypeKHR type,
                      std::span<const vk::AccelerationStructureGeometryKHR> geometries,
                      std::span<const vk::AccelerationStructureBuildRangeInfoKHR> ranges) {
    const auto device = instance.GetDevice();
    vk::AccelerationStructureBuildGeometryInfoKHR info{
        .type = type,
        .flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastBuild,
        .mode = vk::BuildAccelerationStructureModeKHR::eBuild,
        .geometryCount = static_cast<u32>(geometries.size()),
        .pGeometries = geometries.data(),
    };
    std::array<u32, NumKinds> counts{};
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        counts[i] = ranges[i].primitiveCount;
    }
    vk::AccelerationStructureBuildSizesInfoKHR sizes;
    device.getAccelerationStructureBuildSizesKHR(
        vk::AccelerationStructureBuildTypeKHR::eDevice, &info, counts.data(), &sizes);
    if (!structure.handle || structure.size < sizes.accelerationStructureSize) {
        if (structure.handle) {
            Release(std::move(structure.handle));
            Release(std::move(*structure.buffer));
        }
        structure.size = sizes.accelerationStructureSize * 5 / 4;
        structure.buffer = MakeBuffer(structure.size,
                                      BufferUsage::eAccelerationStructureStorageKHR |
                                          BufferUsage::eShaderDeviceAddress,
                                      MemoryType::DeviceLocal);
        structure.handle = Check<"create acceleration structure">(
            device.createAccelerationStructureKHRUnique({
                .buffer = structure.buffer->buffer,
                .size = structure.size,
                .type = type,
            }));
    }
    constexpr vk::DeviceSize ScratchAlignment = 256;
    if (!structure.scratch || structure.scratch_size < sizes.buildScratchSize) {
        if (structure.scratch) {
            Release(std::move(*structure.scratch));
        }
        structure.scratch_size = sizes.buildScratchSize * 5 / 4;
        structure.scratch = MakeBuffer(structure.scratch_size + ScratchAlignment,
                                       BufferUsage::eStorageBuffer |
                                           BufferUsage::eShaderDeviceAddress,
                                       MemoryType::DeviceLocal);
    }
    info.dstAccelerationStructure = *structure.handle;
    info.scratchData.deviceAddress =
        (structure.scratch->bda_addr + ScratchAlignment - 1) & ~(ScratchAlignment - 1);
    const auto* first_range = ranges.data();
    scheduler.CommandBuffer().buildAccelerationStructuresKHR(1, &info, &first_range);
}

/// Brings positions of the shadow map back to the world, and builds what the rays go through.
bool RayTracer::BuildStructures(const GameConstants& constants) {
    const auto from_shadow = Invert(ToShadow(constants));
    if (!from_shadow) {
        return false;
    }

    std::vector<vk::AccelerationStructureInstanceKHR> placed;
    placed.reserve(MaxCascades + MaxObjects);
    constexpr u32 FirstObject = GeometryWords * NumKinds * MaxCascades;
    mesh_list.assign(FirstObject + ObjectWords * MaxObjects, 0);
    // The rays read the corners of what they hit there. Vulkan has a query for that, but the one of
    // AMD's driver reads outside of its memory, and then the GPU is lost.
    const auto set_address = [this](u32 index, vk::DeviceAddress address) {
        mesh_list[index] = static_cast<u32>(address);
        mesh_list[index + 1] = static_cast<u32>(address >> 32);
    };
    for (u32 i = 0; i < MaxCascades; ++i) {
        auto& cascade = cascades[i];
        if (!cascade.is_drawn) {
            continue;
        }
        BuildGeometry geometry;
        for (u32 kind = 0; kind < NumKinds; ++kind) {
            const auto& vertices = cascade.vertices[kind];
            if (kind == Indirect && !cascade.has_indirect) {
                continue;
            }
            const u32 count = std::min(vertices.used, vertices.capacity) / 3;
            if (!vertices.buffer || count == 0) {
                continue;
            }
            geometry.geometries[geometry.count] = {
                .geometryType = vk::GeometryTypeKHR::eTriangles,
                .geometry{.triangles{
                    .vertexFormat = vk::Format::eR32G32B32Sfloat,
                    .vertexData{.deviceAddress = vertices.buffer->bda_addr},
                    .vertexStride = VertexSize,
                    .maxVertex = count * 3 - 1,
                    .indexType = vk::IndexType::eNoneKHR,
                }},
                .flags = kind == Solid ? vk::GeometryFlagBitsKHR::eOpaque
                                       : vk::GeometryFlagsKHR{},
            };
            geometry.ranges[geometry.count] = {.primitiveCount = count};
            const auto& meshes = cascade.meshes[kind];
            const u32 list = GeometryWords * (NumKinds * i + geometry.count);
            mesh_list[list + 2] = kind;
            set_address(list + 3, vertices.buffer->bda_addr);
            if (mesh_list.size() + 2 * meshes.size() <= MaxMeshList) {
                mesh_list[list] = static_cast<u32>(mesh_list.size());
                mesh_list[list + 1] = static_cast<u32>(meshes.size());
                for (const auto& mesh : meshes) {
                    mesh_list.insert(mesh_list.end(), {mesh.first_triangle, mesh.colors});
                }
            }
            ++geometry.count;
        }
        if (geometry.count == 0) {
            continue;
        }
        Build(cascade.structure, vk::AccelerationStructureTypeKHR::eBottomLevel,
              std::span{geometry.geometries}.first(geometry.count),
              std::span{geometry.ranges}.first(geometry.count));

        // Clip space, the texture of this cascade, that of the first one, and then the world.
        std::array<double, 3> offset{};
        std::array<double, 3> scale{1.0, 1.0, 1.0};
        if (i > 0) {
            const auto* game = &constants.pixel[CascadeConstant + (i - 1) * 4];
            offset = {game[0], game[1], game[2]};
            scale = {game[3], game[3], constants.pixel[DepthScaleConstant + i - 1]};
        }
        std::array<double, 3> factor;
        std::array<double, 3> added;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            factor[axis] = cascade.viewport.scale[axis] / scale[axis];
            added[axis] = cascade.viewport.offset[axis] / scale[axis] - offset[axis];
        }
        auto& instance_ = placed.emplace_back();
        for (std::size_t r = 0; r < 3; ++r) {
            double last = (*from_shadow)[12 + r];
            for (std::size_t c = 0; c < 3; ++c) {
                const double value = (*from_shadow)[c * 4 + r];
                instance_.transform.matrix[r][c] = static_cast<float>(value * factor[c]);
                last += value * added[c];
            }
            instance_.transform.matrix[r][3] = static_cast<float>(last);
        }
        if (cascade.has_camera) {
            // The matrices for looking something up in the shadow map move it a little away from the
            // sun, to have no false shadows. This is where it really is.
            std::memcpy(&instance_.transform.matrix, cascade.to_world.data(),
                        sizeof(cascade.to_world));
        }
        instance_.instanceCustomIndex = i;
        instance_.mask = 1u << i;
        instance_.flags =
            static_cast<u32>(vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);
        instance_.accelerationStructureReference =
            instance.GetDevice().getAccelerationStructureAddressKHR(
                {.accelerationStructure = *cascade.structure.handle});
    }
    if (placed.empty()) {
        return false;
    }

    BuildObjects();
    u32 num_objects = 0;
    for (const auto& [key, object] : objects) {
        if (!object.structure.handle || casters.contains(object.mesh) ||
            num_objects == MaxObjects) {
            continue;
        }
        auto& instance_ = placed.emplace_back();
        for (std::size_t i = 0; i < 3; ++i) {
            instance_.transform.matrix[i][i] = 1.0f;
        }
        instance_.instanceCustomIndex = MaxCascades + num_objects;
        instance_.mask = 1u << MaxCascades;
        instance_.flags =
            static_cast<u32>(vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);
        instance_.accelerationStructureReference =
            instance.GetDevice().getAccelerationStructureAddressKHR(
                {.accelerationStructure = *object.structure.handle});
        const u32 list = FirstObject + ObjectWords * num_objects;
        mesh_list[list] = FindColors(object.colors_key, object.num_vertices / 3);
        set_address(list + 1, object.positions->bda_addr);
        ++num_objects;
    }

    scheduler.CommandBuffer().updateBuffer(instances->buffer, 0,
                                           placed.size() * sizeof(placed.front()), placed.data());
    constexpr std::size_t MaxUpdate = 65536 / sizeof(u32);
    for (std::size_t first = 0; first < mesh_list.size(); first += MaxUpdate) {
        const std::size_t count = std::min(mesh_list.size() - first, MaxUpdate);
        scheduler.CommandBuffer().updateBuffer(mesh_lists->buffer, first * sizeof(u32),
                                               count * sizeof(u32), &mesh_list[first]);
    }
    Barrier();
    const vk::AccelerationStructureGeometryKHR geometry{
        .geometryType = vk::GeometryTypeKHR::eInstances,
        .geometry{.instances{
            .sType = vk::StructureType::eAccelerationStructureGeometryInstancesDataKHR,
            .data{.deviceAddress = instances->bda_addr},
        }},
    };
    const vk::AccelerationStructureBuildRangeInfoKHR range{
        .primitiveCount = static_cast<u32>(placed.size()),
    };
    Build(scene, vk::AccelerationStructureTypeKHR::eTopLevel, std::span{&geometry, 1},
          std::span{&range, 1});
    Barrier();
    return true;
}

/// Makes room for as many vertices as this frame had, and some more.
void RayTracer::PrepareNextFrame() {
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.copyBuffer(counters->buffer, read_counters->buffer,
                      vk::BufferCopy{.size = sizeof(u32) * MaxCascades});
    for (u32 i = 0; i < MaxCascades; ++i) {
        for (u32 kind = 0; kind < NumKinds; ++kind) {
            auto& vertices = cascades[i].vertices[kind];
            std::swap(vertices, cascades[i].built[kind]);
            const bool is_indirect = kind == Indirect;
            const u32 used =
                is_indirect ? counted[i] / VertexSize : cascades[i].built[kind].used;
            u32 needed = std::min(used, LastCapacity) / 4 * 5;
            if (!vertices.buffer || (needed > vertices.capacity && vertices.capacity < LastCapacity)) {
                needed = std::clamp(needed / 4 * 5, FirstCapacity, LastCapacity);
                needed -= needed % 3;
                if (vertices.buffer) {
                    Release(std::move(*vertices.buffer));
                }
                vertices.capacity = needed;
                vertices.buffer = MakeBuffer(
                    vk::DeviceSize{needed} * VertexSize,
                    BufferUsage::eTransformFeedbackBufferEXT | BufferUsage::eTransferDst |
                        BufferUsage::eShaderDeviceAddress |
                        BufferUsage::eAccelerationStructureBuildInputReadOnlyKHR,
                    MemoryType::DeviceLocal);
            }
            if (is_indirect) {
                // Nobody knows on the CPU how many vertices there will be. What isn't written stays
                // NaN, which is how a triangle is left out.
                vertices.used = std::min(needed / 3 * 3 + 3 * 1024, vertices.capacity);
                cmdbuf.fillBuffer(vertices.buffer->buffer, 0, vk::WholeSize, 0xffffffff);
                cascades[i].has_indirect = false;
                cascades[i].has_old_indirect = false;
            }
        }
    }
    Barrier();
}

bool RayTracer::Trace(const Images& images, const GameConstants& game) {
    scheduler.EndRendering();
    if (!trace_pipeline) {
        CreatePipelines();
    }
    // The shadows of the lamps are next to the bounced light.
    if (const bool has_second = TracesBounces() || TracesShadows();
        size != images.size || has_bounces != has_second) {
        CreateImages(images.size, has_second);
    }
    if (is_noisy && !has_raw) {
        constexpr auto format = vk::Format::eR16G16B16A16Sfloat;
        CreateImage(raw.main, size, format, "Raw traced light");
        CreateImage(raw.bounces, has_bounces ? size : vk::Extent2D{1, 1}, format,
                    "Raw bounced light");
        has_raw = true;
    }
    Barrier();
    if (shadow_map != images.shadow_map_address) {
        DropShadowMap();
    }
    sun_map = images.shadow_map_address;
    // No more rays go through the scene of the last frame, even when there is no new one.
    has_scene = false;
    for (auto& object : forgotten) {
        Release(std::move(object));
    }
    forgotten.clear();
    ForgetObjects();
    const bool can_trace = BuildStructures(game);
    PrepareNextFrame();
    if (can_trace) {
        previous_casters.swap(casters);
    }
    // What the game doesn't draw again is out of date.
    const auto drawn = std::ranges::find_if_not(cascades, &Cascade::is_drawn) - cascades.begin();
    DropShadowMap();

    const auto from_view = Invert(ToMatrix(game.to_view));
    const auto to_shadow = ToShadow(game);
    const auto from_shadow = Invert(to_shadow);
    if (!can_trace || !from_view || !from_shadow) {
        starts_over = true;
        return false;
    }

    Matrix screen_to_view;
    for (std::size_t i = 0; i < 4; ++i) {
        screen_to_view[i] = game.vertex[i];
        screen_to_view[4 + i] = game.vertex[4 + i];
        screen_to_view[8 + i] = game.pixel[ToViewDepthConstant + i];
        screen_to_view[12 + i] = game.vertex[12 + i];
    }
    const auto to_world = Multiply(*from_view, screen_to_view);
    const auto to_previous = Invert(previous_to_world);
    previous_to_world = to_world;

    Constants values{};
    std::ranges::copy(to_world, values.to_world.begin());
    if (to_previous) {
        std::ranges::copy(*to_previous, values.to_previous.begin());
    } else {
        starts_over = true;
    }
    std::ranges::copy(to_shadow, values.to_shadow.begin());
    values.cascades[0] = {0.0f, 0.0f, 0.0f, 1.0f};
    values.cascade_depth_scale[0] = 1.0f;
    for (std::size_t i = 1; i < MaxCascades; ++i) {
        std::copy_n(&game.pixel[CascadeConstant + (i - 1) * 4], 4, values.cascades[i].begin());
        values.cascade_depth_scale[i] = game.pixel[DepthScaleConstant + i - 1];
    }
    // The sun is where the depth of the shadow map gets smaller while its x and y stay.
    const double length = std::hypot((*from_shadow)[8], (*from_shadow)[9], (*from_shadow)[10]);
    for (std::size_t i = 0; i < 3; ++i) {
        values.sun[i] = static_cast<float>(-(*from_shadow)[8 + i] / length);
        values.eye[i] = static_cast<float>((*from_view)[12 + i]);
    }
    for (std::size_t c = 0; c < 4; ++c) {
        for (std::size_t r = 0; r < 4; ++r) {
            values.view_depth[c] += game.pixel[ViewDepthConstant + r] * game.to_view[c * 4 + r];
        }
    }
    values.sun[3] = 0.0047f; // As seen from the earth.
    values.viewport = game.viewport;
    values.previous_eye = previous_eye;
    if (std::hypot(values.eye[0] - previous_eye[0], values.eye[1] - previous_eye[1],
                   values.eye[2] - previous_eye[2]) > 60.0f) {
        // Another place. The structures stay until the GPU is done with this frame.
        for (auto& [key, object] : objects) {
            Remove(std::move(object));
        }
        objects.clear();
    }
    previous_eye = values.eye;
    values.fade = {game.pixel[FadeConstant], game.pixel[FadeConstant + 1],
                   game.pixel[FarValueConstant], 0.0f};
    values.size = {static_cast<s32>(size.width), static_cast<s32>(size.height),
                   static_cast<s32>(frame), starts_over};
    const auto& settings = GetSettings();
    const int path_rays = Settings::NumPathRays(settings.path_tracing);
    values.counts = {static_cast<s32>(drawn),
                     path_rays ? path_rays : Settings::NumRays(settings.ray_traced_shadows),
                     path_rays ? path_rays
                               : std::max(Settings::NumRays(settings.ray_traced_occlusion),
                                          Settings::NumRays(settings.ray_traced_bounces)),
                     has_bounces};

    std::vector<Lamp> all_lamps;
    for (const auto& kind : lamps) {
        if (kind.frame + 1 >= frame) {
            const auto room = std::min<std::size_t>(MaxLamps - all_lamps.size(), kind.list.size());
            all_lamps.insert(all_lamps.end(), kind.list.begin(), kind.list.begin() + room);
        }
    }
    values.path = {Settings::NumPathBounces(settings.path_tracing),
                   static_cast<s32>(all_lamps.size()), TracesShadows() && !all_lamps.empty(),
                   TracesBounces()};
    // Something has to be bound even when there is none.
    const bool has_sky = static_cast<bool>(sky_image.imageView);
    if (!has_sky) {
        sky_image = images.shadow_map;
    }
    sky_image.sampler = *sampler;
    values.sky = {sky_color[0], sky_color[1], sky_color[2], has_sky ? 1.0f : 0.0f};
    values.occlusion = {1.5f, 0.01f, 0.002f, 6.0f};
    if (const auto to_screen = Invert(to_world)) {
        std::ranges::copy(*to_screen, values.to_screen.begin());
    }

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.updateBuffer(constants_buffer->buffer, 0, sizeof(values), &values);
    if (!all_lamps.empty()) {
        cmdbuf.updateBuffer(lamps_buffer->buffer, 0, all_lamps.size() * sizeof(Lamp),
                            all_lamps.data());
    }
    Barrier();

    const auto dispatch = [&](vk::Pipeline pipeline, const Signal& from, const Signal& to,
                              const Signal& past, Step step) {
        const vk::WriteDescriptorSetAccelerationStructureKHR structure{
            .accelerationStructureCount = 1,
            .pAccelerationStructures = &*scene.handle,
        };
        const auto storage = [](const OwnImage& image) {
            return vk::DescriptorImageInfo{
                .imageView = *image.view,
                .imageLayout = vk::ImageLayout::eGeneral,
            };
        };
        const std::array infos{
            vk::DescriptorImageInfo{}, images.depth,        images.normal,
            images.shadow_map,         images.velocity,     vk::DescriptorImageInfo{},
            storage(from.main),        storage(to.main),    storage(past.main),
            storage(sun_image),        storage(occlusion_image),
        };
        const std::array bounces{
            storage(from.bounces),
            storage(to.bounces),
            storage(past.bounces),
        };
        const std::array buffers{
            vk::DescriptorBufferInfo{.buffer = constants_buffer->buffer,
                                     .range = sizeof(Constants)},
            vk::DescriptorBufferInfo{.buffer = mesh_lists->buffer, .range = vk::WholeSize},
            vk::DescriptorBufferInfo{.buffer = colors->buffer, .range = vk::WholeSize},
            vk::DescriptorBufferInfo{.buffer = lamps_buffer->buffer, .range = vk::WholeSize},
        };
        boost::container::static_vector<vk::WriteDescriptorSet, NumBindings> writes;
        for (u32 i = 0; i < NumBindings; ++i) {
            if ((i >= 13 && i <= 15) || (i >= 20 && i <= 22) || i == 24) {
                continue; // For the other shaders.
            }
            const bool is_buffer = i == 5 || i == 11 || i == 12 || i == 19;
            writes.push_back({
                .pNext = i == 0 ? &structure : nullptr,
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType = BindingType(i),
                .pImageInfo = i == 0 || is_buffer ? nullptr
                              : i == 23           ? &sky_image
                              : i >= 16           ? &bounces[i - 16]
                                                  : &infos[i],
                .pBufferInfo = is_buffer ? &buffers[i == 5 ? 0 : i == 19 ? 3 : i - 10] : nullptr,
            });
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, writes);
        cmdbuf.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(step), &step);
        cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
        Barrier();
    };
    const auto& now = history[frame % 2];
    const auto& past = history[(frame + 1) % 2];
    if (TracesShadows() || TracesOcclusion()) {
        const auto& traced = is_noisy ? raw : work[0];
        dispatch(*trace_pipeline, work[1], traced, past, {});
        dispatch(*temporal_pipeline, traced, now, past, {});
        dispatch(*spatial_pipeline, now, work[0], past, {.stride = 1});
        dispatch(*spatial_pipeline, work[0], work[1], past, {.stride = 2});
        dispatch(*spatial_pipeline, work[1], work[0], past, {.stride = 4, .is_last = 1});
        if (is_noisy) {
            // Puts the raw shadows in their place. Paths bring their own occlusion with them.
            dispatch(*spatial_pipeline, raw, work[1], past,
                     {.stride = 0, .is_last = TracesPaths() ? 2 : 1});
        }
        starts_over = false;
    } else {
        starts_over = true;
    }
    ++frame;
    velocity = images.velocity;
    has_scene = true;
    has_learned = false;
    return true;
}

vk::Image RayTracer::Reflect(const ReflectionImages& images) {
    if (!has_scene || !has_surface || !glow_picture.is_new) {
        return {};
    }
    scheduler.EndRendering();
    const std::size_t which = images.far_distance != 0.0f;
    if (reflection_sizes[which] != images.size) {
        CreateImage(reflections[which], images.size, vk::Format::eR16G16B16A16Sfloat,
                    "Traced reflections");
        reflection_sizes[which] = images.size;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    if (num_colors >= MaxColors) {
        // The lists of this frame still have the old places, which are fine again in the next.
        cmdbuf.fillBuffer(colors->buffer, 0, vk::WholeSize, 0);
        mesh_colors.clear();
        num_colors = 1;
        has_scene = false;
        Barrier();
        return {};
    }
    Barrier();

    const vk::WriteDescriptorSetAccelerationStructureKHR structure{
        .accelerationStructureCount = 1,
        .pAccelerationStructures = &*scene.handle,
    };
    const vk::DescriptorImageInfo result{
        .imageView = *reflections[which].view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    const std::array buffers{
        vk::DescriptorBufferInfo{.buffer = constants_buffer->buffer, .range = sizeof(Constants)},
        vk::DescriptorBufferInfo{.buffer = mesh_lists->buffer, .range = vk::WholeSize},
        vk::DescriptorBufferInfo{.buffer = colors->buffer, .range = vk::WholeSize},
        vk::DescriptorBufferInfo{.buffer = lamps_buffer->buffer, .range = vk::WholeSize},
    };
    const vk::DescriptorImageInfo glow{
        .imageView = *glow_picture.own.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    boost::container::static_vector<vk::WriteDescriptorSet, NumBindings> writes;
    const auto add = [&](u32 binding, const vk::DescriptorImageInfo* image,
                         const vk::DescriptorBufferInfo* buffer) {
        writes.push_back({
            .pNext = binding == 0 ? &structure : nullptr,
            .dstBinding = binding,
            .descriptorCount = 1,
            .descriptorType = BindingType(binding),
            .pImageInfo = image,
            .pBufferInfo = buffer,
        });
    };
    add(0, nullptr, nullptr);
    add(1, &images.depth, nullptr);
    add(2, &images.normal, nullptr);
    add(3, &images.shadow_map, nullptr);
    add(5, nullptr, &buffers[0]);
    add(7, &result, nullptr);
    add(11, nullptr, &buffers[1]);
    add(12, nullptr, &buffers[2]);
    add(13, &images.lit, nullptr);
    add(14, &images.game, nullptr);
    add(15, &images.mask, nullptr);
    add(19, nullptr, &buffers[3]);
    add(20, &surface.albedo, nullptr);
    add(21, &surface.material, nullptr);
    add(22, &glow, nullptr);
    add(23, &sky_image, nullptr);
    const auto& settings = GetSettings();
    const Step step{
        .far_distance = images.far_distance,
        .num_rays = TracesPaths() ? Settings::NumPathRays(settings.path_tracing)
                                  : Settings::NumRays(settings.ray_traced_reflections),
    };
    const auto dispatch = [&](vk::Pipeline pipeline, vk::Extent2D pixels, u32 block) {
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, writes);
        cmdbuf.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(step), &step);
        cmdbuf.dispatch((pixels.width + block - 1) / block, (pixels.height + block - 1) / block, 1);
        Barrier();
    };
    if (!has_learned) {
        dispatch(*learn_pipeline, size, 64);
        has_learned = true;
    }
    if (!TracesReflections()) {
        return {};
    }
    dispatch(*reflect_pipeline, images.size, 8);
    if (MakesLargeReflections() && which == 0) {
        if (!is_noisy) {
            FilterReflections(images);
        }
        has_large_reflections = true; // The game still has to bring its own to this size.
        return {};
    }
    return reflections[which].image.image;
}

void RayTracer::FilterReflections(const ReflectionImages& images) {
    if (images.size != size) {
        return;
    }
    if (reflection_history_size != size) {
        for (auto& image : reflection_history) {
            CreateImage(image, size, vk::Format::eR16G16B16A16Sfloat, "Reflection history");
        }
        reflection_history_size = size;
        reflection_history_frame = 0;
        Barrier();
    }
    // Trace has already counted this frame, and has kept how many frames each pixel is known for.
    const auto& now = reflection_history[(frame - 1) % 2];
    const auto& past = reflection_history[frame % 2];
    if (reflection_history_frame + 1 != frame) {
        starts_over = true; // There is nothing of the last frame here, so the count has to be new.
    }
    const bool is_first = std::exchange(reflection_history_frame, frame) + 1 != frame;

    const auto cmdbuf = scheduler.CommandBuffer();
    const auto dispatch = [&](const OwnImage& from, const OwnImage& to, s32 stride) {
        const auto storage = [](const OwnImage& image) {
            return vk::DescriptorImageInfo{
                .imageView = *image.view,
                .imageLayout = vk::ImageLayout::eGeneral,
            };
        };
        const vk::DescriptorBufferInfo constants{.buffer = constants_buffer->buffer,
                                                 .range = sizeof(Constants)};
        const std::array<std::pair<u32, vk::DescriptorImageInfo>, 8> infos{{
            {1, images.depth},
            {2, images.normal},
            {4, velocity},
            {6, storage(from)},
            {7, storage(to)},
            {8, storage(past)},
            {16, storage(history[(frame - 1) % 2].main)},
            {18, storage(history[frame % 2].main)},
        }};
        boost::container::static_vector<vk::WriteDescriptorSet, NumBindings> writes;
        writes.push_back({
            .dstBinding = 5,
            .descriptorCount = 1,
            .descriptorType = BindingType(5),
            .pBufferInfo = &constants,
        });
        for (const auto& [binding, info] : infos) {
            writes.push_back({
                .dstBinding = binding,
                .descriptorCount = 1,
                .descriptorType = BindingType(binding),
                .pImageInfo = &info,
            });
        }
        const Step step{.stride = stride};
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *mirrors_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, writes);
        cmdbuf.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(step), &step);
        cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
        Barrier();
    };
    auto& picture = reflections[0];
    if (is_first) {
        // What is left in there is of another time, or nothing at all.
        dispatch(picture, now, 1);
    } else {
        dispatch(picture, now, 0);
    }
    dispatch(now, picture, 1);
    dispatch(picture, work[1].main, 2);
    dispatch(work[1].main, picture, 4);
}

void RayTracer::SetLight(const std::array<float, 3>& sun, vk::Buffer exposure,
                         vk::DeviceSize offset) {
    if (!colors) {
        return;
    }
    scheduler.EndRendering();
    Barrier();
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.updateBuffer(colors->buffer, 0, sizeof(sun), sun.data());
    cmdbuf.copyBuffer(exposure, colors->buffer,
                      vk::BufferCopy{
                          .srcOffset = offset,
                          .dstOffset = sizeof(sun),
                          .size = sizeof(float),
                      });
    Barrier();
}

vk::Image RayTracer::Convert(vk::Image from, vk::Extent2D extent, vk::Format format) {
    // Each size and format keeps its own, as every frame needs the same few.
    auto it = std::ranges::find_if(converted, [&](const Converted& image) {
        return image.own.image.image && image.size == extent && image.format == format;
    });
    if (it == converted.end()) {
        std::ranges::rotate(converted, converted.end() - 1);
        it = converted.begin();
        CreateImage(it->own, extent, format, "Converted picture");
        it->size = extent;
        it->format = format;
    }
    constexpr vk::ImageSubresourceLayers layers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .layerCount = 1,
    };
    const std::array corners{
        vk::Offset3D{0, 0, 0},
        vk::Offset3D{static_cast<s32>(extent.width), static_cast<s32>(extent.height), 1},
    };
    scheduler.EndRendering();
    Barrier();
    scheduler.CommandBuffer().blitImage(from, vk::ImageLayout::eGeneral, it->own.image.image,
                                        vk::ImageLayout::eGeneral,
                                        vk::ImageBlit{
                                            .srcSubresource = layers,
                                            .srcOffsets = corners,
                                            .dstSubresource = layers,
                                            .dstOffsets = corners,
                                        },
                                        vk::Filter::eNearest);
    Barrier();
    return it->own.image.image;
}

void RayTracer::KeepPicture(vk::Image picture, vk::Extent2D extent, vk::Format format) {
    // The first one of a frame has only what glows.
    auto& kept = glow_picture.is_new ? before_lamps : glow_picture;
    if (!has_scene) {
        return;
    }
    scheduler.EndRendering();
    if (!kept.own.image.image || kept.size != extent || kept.format != format) {
        CreateImage(kept.own, extent, format, "Kept picture");
        kept.size = extent;
        kept.format = format;
    }
    Barrier();
    constexpr vk::ImageSubresourceLayers layers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .layerCount = 1,
    };
    scheduler.CommandBuffer().copyImage(picture, vk::ImageLayout::eTransferSrcOptimal,
                                        kept.own.image.image, vk::ImageLayout::eGeneral,
                                        vk::ImageCopy{
                                            .srcSubresource = layers,
                                            .dstSubresource = layers,
                                            .extent{extent.width, extent.height, 1},
                                        });
    Barrier();
    kept.is_new = true;
}

/// Runs a shader that makes a new picture of that of the game. The writes may lack the result.
void RayTracer::AddTo(vk::Pipeline pipeline, std::span<const vk::WriteDescriptorSet> writes) {
    const vk::DescriptorBufferInfo constants{
        .buffer = constants_buffer->buffer,
        .range = sizeof(Constants),
    };
    const vk::DescriptorImageInfo result{
        .imageView = *lit_image.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    const vk::DescriptorImageInfo traced{
        .imageView = *work[1].main.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    const vk::DescriptorImageInfo bounces{
        .imageView = *work[0].bounces.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    const vk::DescriptorImageInfo shown_bounces{
        .imageView = is_noisy ? *raw.bounces.view : *work[0].bounces.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    boost::container::static_vector<vk::WriteDescriptorSet, NumBindings> all(writes.begin(),
                                                                             writes.end());
    all.push_back({
        .dstBinding = 5,
        .descriptorCount = 1,
        .descriptorType = BindingType(5),
        .pBufferInfo = &constants,
    });
    all.push_back(WriteImage(6, traced));
    all.push_back(WriteImage(7, result));
    all.push_back(WriteImage(16, bounces));
    all.push_back(WriteImage(18, shown_bounces));
    scheduler.EndRendering();
    Barrier();
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, all);
    cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
    Barrier();
}

vk::Image RayTracer::AddBounces(const SurfaceImages& images) {
    if (!has_scene || !glow_picture.is_new || images.size != size) {
        return {};
    }
    surface = images;
    has_surface = true;
    if (is_noisy) {
        MakeGuides();
    }
    if (!TracesBounces()) {
        return {};
    }
    const vk::DescriptorBufferInfo all_colors{.buffer = colors->buffer, .range = vk::WholeSize};
    const vk::DescriptorImageInfo glow{
        .imageView = *glow_picture.own.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    AddTo(*add_pipeline, std::array{
                             WriteImage(1, images.depth),
                             WriteImage(2, images.normal),
                             vk::WriteDescriptorSet{
                                 .dstBinding = 12,
                                 .descriptorCount = 1,
                                 .descriptorType = BindingType(12),
                                 .pBufferInfo = &all_colors,
                             },
                             WriteImage(14, images.game),
                             WriteImage(20, images.albedo),
                             WriteImage(21, images.material),
                             WriteImage(22, glow),
                         });
    return lit_image.image.image;
}

void RayTracer::MakeGuides() {
    constexpr std::array names{"Diffuse color", "Specular color", "Normal and roughness"};
    if (guides_size != size) {
        for (std::size_t i = 0; i < guides.size(); ++i) {
            CreateImage(guides[i], size, vk::Format::eR16G16B16A16Sfloat, names[i]);
        }
        guides_size = size;
    }
    std::array<vk::DescriptorImageInfo, 3> results;
    for (std::size_t i = 0; i < guides.size(); ++i) {
        results[i] = {.imageView = *guides[i].view, .imageLayout = vk::ImageLayout::eGeneral};
    }
    const vk::DescriptorBufferInfo constants{
        .buffer = constants_buffer->buffer,
        .range = sizeof(Constants),
    };
    const std::array writes{
        WriteImage(1, surface.depth),
        WriteImage(2, surface.normal),
        vk::WriteDescriptorSet{
            .dstBinding = 5,
            .descriptorCount = 1,
            .descriptorType = BindingType(5),
            .pBufferInfo = &constants,
        },
        WriteImage(7, results[0]),
        WriteImage(17, results[1]),
        WriteImage(20, surface.albedo),
        WriteImage(21, surface.material),
        WriteImage(24, results[2]),
    };
    scheduler.EndRendering();
    Barrier();
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *guides_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, writes);
    cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
    Barrier();
    has_guides = true;
}

std::optional<std::array<vk::Image, 3>> RayTracer::Guides() const {
    if (!has_guides) {
        return std::nullopt;
    }
    return std::array<vk::Image, 3>{guides[0].image.image, guides[1].image.image,
                                    guides[2].image.image};
}

vk::Image RayTracer::ShadeLamps(const vk::DescriptorImageInfo& game, vk::Extent2D extent) {
    if (!has_scene || !TracesShadows() || !before_lamps.is_new || extent != size) {
        return {};
    }
    const vk::DescriptorImageInfo before{
        .imageView = *before_lamps.own.view,
        .imageLayout = vk::ImageLayout::eGeneral,
    };
    AddTo(*lamps_pipeline, std::array{WriteImage(14, game), WriteImage(22, before)});
    return lit_image.image.image;
}

void RayTracer::SetLamps(std::span<const float> values, bool are_spots,
                         const std::array<float, 16>& to_view) {
    auto& kind = lamps[are_spots];
    kind.list.clear();
    kind.frame = frame;
    const auto from_view = Invert(ToMatrix(to_view));
    if (!from_view) {
        return;
    }
    const auto to_world = [&](std::span<const float, 3> value, double w) {
        std::array<float, 3> result;
        for (std::size_t r = 0; r < 3; ++r) {
            result[r] = static_cast<float>((*from_view)[r] * value[0] +
                                           (*from_view)[4 + r] * value[1] +
                                           (*from_view)[8 + r] * value[2] + (*from_view)[12 + r] * w);
        }
        return result;
    };
    const std::size_t stride = are_spots ? 24 : 44;
    for (; values.size() >= stride; values = values.subspan(stride)) {
        const auto place = to_world(values.first<3>(), 1.0);
        const float range = values[7];
        const float brightness = std::max({values[4], values[5], values[6]});
        // The sparks that fly around light only what they nearly touch.
        if (!(range > 0.5f) || !(brightness > 0.0f) || !std::isfinite(brightness * place[0])) {
            continue;
        }
        Lamp lamp{
            .place{place[0], place[1], place[2], values[3]},
            .color{values[4], values[5], values[6], range},
            .more{values[11], values[are_spots ? 21 : 40], 1.0f, 0.0f},
        };
        if (std::hypot(values[0], values[1], values[2]) < 0.5f) {
            lamp.more[2] = 0.0f; // It moves with the camera to brighten things up.
        }
        if (are_spots) {
            const auto direction = to_world(values.subspan<16, 3>(), 0.0);
            lamp.direction = {direction[0], direction[1], direction[2], values[20]};
            lamp.more[3] = values[19];
        }
        kind.list.push_back(lamp);
    }
}

} // namespace Port
