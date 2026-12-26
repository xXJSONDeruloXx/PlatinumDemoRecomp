// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include "common/assert.h"
#include "common/logging/log.h"
#include "port/ray_tracer.h"
#include "port/settings.h"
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
constexpr u32 FirstCapacity = 3 * 256 * 1024;
constexpr u32 LastCapacity = 3 * 8 * 1024 * 1024;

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
};

struct Step {
    s32 stride;
    s32 is_last;
};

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

/// From the world to the texture of the first cascade.
Matrix ToShadow(const RayTracer::GameConstants& game) {
    Matrix result = ToMatrix(std::span{game.pixel}.first<16>());
    for (std::size_t c = 0; c < 4; ++c) {
        result[c * 4 + 3] = c == 3 ? 1.0 : 0.0;
    }
    return Multiply(result, ToMatrix(game.to_view));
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

bool RayTracer::TracesShadows() const {
    return GetSettings().ray_traced_shadows != Settings::RaysOff;
}

bool RayTracer::TracesOcclusion() const {
    return GetSettings().ray_traced_occlusion != Settings::RaysOff;
}

bool RayTracer::IsEnabled() const {
    return GetSettings().ray_tracing && (TracesShadows() || TracesOcclusion()) &&
           instance.IsRayTracingSupported() &&
           instance.IsVertexInputDynamicState();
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
    std::array<vk::DescriptorSetLayoutBinding, 11> bindings;
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {
            .binding = i,
            .descriptorType = i == 0   ? vk::DescriptorType::eAccelerationStructureKHR
                              : i < 5  ? vk::DescriptorType::eSampledImage
                              : i == 5 ? vk::DescriptorType::eUniformBuffer
                                       : vk::DescriptorType::eStorageImage,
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
        .size = sizeof(Step),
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
    instances = MakeBuffer(sizeof(vk::AccelerationStructureInstanceKHR) * MaxCascades,
                           BufferUsage::eTransferDst | BufferUsage::eShaderDeviceAddress |
                               BufferUsage::eAccelerationStructureBuildInputReadOnlyKHR,
                           MemoryType::DeviceLocal);
    constants_buffer =
        MakeBuffer(sizeof(Constants), BufferUsage::eTransferDst | BufferUsage::eUniformBuffer,
                   MemoryType::DeviceLocal);
}

void RayTracer::CreateImages(vk::Extent2D size_) {
    size = size_;
    starts_over = true;
    const auto device = instance.GetDevice();
    const auto create = [&](OwnImage& own, vk::Format format, const char* name) {
        if (own.image.image) {
            Release(std::move(own));
        }
        own.image = VideoCore::UniqueImage(device, instance.GetAllocator());
        own.image.Create({
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent{size.width, size.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc,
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
    };
    for (auto& image : history) {
        create(image, vk::Format::eR16G16B16A16Sfloat, "Ray tracing history");
    }
    for (auto& image : work) {
        create(image, vk::Format::eR16G16B16A16Sfloat, "Ray tracing work");
    }
    create(sun_image, vk::Format::eR8Unorm, "Traced sun shadow");
    create(occlusion_image, vk::Format::eR8Unorm, "Traced occlusion");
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

void RayTracer::StartCascade(u32 cascade) {
    if (cascade < MaxCascades) {
        cascades[cascade].vertices[Solid].used = 0;
        cascades[cascade].vertices[WithHoles].used = 0;
        cascades[cascade].is_drawn = false;
        cascades[cascade].has_indirect = false;
    }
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

void RayTracer::Capture(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code,
                        u32 cascade, bool has_holes, u32 num_vertices, const Viewport& viewport,
                        const Draw& draw) {
    if (cascade >= MaxCascades || num_vertices == 0) {
        return;
    }
    const auto capture = CapturePipeline(pipeline, load_code);
    if (!capture) {
        return;
    }
    cascades[cascade].viewport = viewport;
    cascades[cascade].is_drawn = true;
    auto& vertices = cascades[cascade].vertices[has_holes ? WithHoles : Solid];
    const u32 first = vertices.used;
    vertices.used += num_vertices;
    if (vertices.used <= vertices.capacity) {
        Record(capture, vertices, vk::DeviceSize{first} * VertexSize, false, false, cascade, draw);
    }
}

void RayTracer::BeforeIndirect() {
    scheduler.EndRendering();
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

    std::array<vk::AccelerationStructureInstanceKHR, MaxCascades> placed{};
    u32 num_placed = 0;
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
        auto& instance_ = placed[num_placed++];
        for (std::size_t r = 0; r < 3; ++r) {
            double last = (*from_shadow)[12 + r];
            for (std::size_t c = 0; c < 3; ++c) {
                const double value = (*from_shadow)[c * 4 + r];
                instance_.transform.matrix[r][c] = static_cast<float>(value * factor[c]);
                last += value * added[c];
            }
            instance_.transform.matrix[r][3] = static_cast<float>(last);
        }
        instance_.instanceCustomIndex = i;
        instance_.mask = 1u << i;
        instance_.flags =
            static_cast<u32>(vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);
        instance_.accelerationStructureReference =
            instance.GetDevice().getAccelerationStructureAddressKHR(
                {.accelerationStructure = *cascade.structure.handle});
    }
    if (num_placed == 0) {
        return false;
    }

    scheduler.CommandBuffer().updateBuffer(instances->buffer, 0, sizeof(placed), placed.data());
    Barrier();
    const vk::AccelerationStructureGeometryKHR geometry{
        .geometryType = vk::GeometryTypeKHR::eInstances,
        .geometry{.instances{
            .sType = vk::StructureType::eAccelerationStructureGeometryInstancesDataKHR,
            .data{.deviceAddress = instances->bda_addr},
        }},
    };
    const vk::AccelerationStructureBuildRangeInfoKHR range{.primitiveCount = num_placed};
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
            const bool is_indirect = kind == Indirect;
            const u32 used = is_indirect ? counted[i] / VertexSize : vertices.used;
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
    if (size != images.size) {
        CreateImages(images.size);
    }
    Barrier();
    const bool can_trace = BuildStructures(game);
    PrepareNextFrame();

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
    previous_eye = values.eye;
    values.fade = {game.pixel[FadeConstant], game.pixel[FadeConstant + 1],
                   game.pixel[FarValueConstant], 0.0f};
    values.size = {static_cast<s32>(size.width), static_cast<s32>(size.height),
                   static_cast<s32>(frame), starts_over};
    s32 num_cascades = 0;
    while (num_cascades < static_cast<s32>(MaxCascades) && cascades[num_cascades].is_drawn) {
        ++num_cascades;
    }
    values.counts = {num_cascades, Settings::NumRays(GetSettings().ray_traced_shadows),
                     Settings::NumRays(GetSettings().ray_traced_occlusion), 0};
    values.occlusion = {1.5f, 0.01f, 0.002f, 0.0f};

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.updateBuffer(constants_buffer->buffer, 0, sizeof(values), &values);
    Barrier();

    const auto dispatch = [&](vk::Pipeline pipeline, const OwnImage& from, const OwnImage& to,
                              const OwnImage& past, Step step) {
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
            storage(from),             storage(to),         storage(past),
            storage(sun_image),        storage(occlusion_image),
        };
        const vk::DescriptorBufferInfo buffer{
            .buffer = constants_buffer->buffer,
            .range = sizeof(Constants),
        };
        std::array<vk::WriteDescriptorSet, infos.size()> writes;
        for (u32 i = 0; i < writes.size(); ++i) {
            writes[i] = {
                .pNext = i == 0 ? &structure : nullptr,
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType = i == 0   ? vk::DescriptorType::eAccelerationStructureKHR
                                  : i < 5  ? vk::DescriptorType::eSampledImage
                                  : i == 5 ? vk::DescriptorType::eUniformBuffer
                                           : vk::DescriptorType::eStorageImage,
                .pImageInfo = i == 0 || i == 5 ? nullptr : &infos[i],
                .pBufferInfo = i == 5 ? &buffer : nullptr,
            };
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0, writes);
        cmdbuf.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(step), &step);
        cmdbuf.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
        Barrier();
    };
    const auto& now = history[frame % 2];
    const auto& past = history[(frame + 1) % 2];
    dispatch(*trace_pipeline, work[1], work[0], past, {});
    dispatch(*temporal_pipeline, work[0], now, past, {});
    dispatch(*spatial_pipeline, now, work[0], past, {.stride = 1});
    dispatch(*spatial_pipeline, work[0], work[1], past, {.stride = 2});
    dispatch(*spatial_pipeline, work[1], work[0], past, {.stride = 4, .is_last = 1});
    for (u32 i = 0; i < MaxCascades; ++i) {
        StartCascade(i); // What the game doesn't draw again is out of date.
    }
    ++frame;
    starts_over = false;
    return true;
}

} // namespace Port
