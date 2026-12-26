// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image.h"

namespace Vulkan {
class GraphicsPipeline;
class Instance;
class Scheduler;
} // namespace Vulkan

namespace Port {

/// Traces the shadow of the sun and ambient occlusion in place of the game's own.
///
/// The geometry comes from the draws into the game's shadow map. It is drawn anew in every frame,
/// for three areas around the camera of growing size, and holds everything that stands between them
/// and the sun, whether it is on the screen or not. Each of these draws is repeated without
/// drawing anything, and the positions that its vertex shader puts out are kept. So animation,
/// wind and cloth need no work of their own. Each area becomes an acceleration structure, and its
/// instance brings the positions from the space of the shadow map back to the world.
///
/// The results go into the images that the game's passes would have written, and the rest of the
/// frame uses them as usual.
class RayTracer {
public:
    // Hashes of the game's pixel shaders.
    static constexpr u64 OcclusionPass = 0x4d3eba80;        ///< Reads normals and velocity.
    static constexpr u64 OcclusionUpsamplePass = 0xa9c6d929; ///< Writes the final occlusion.
    static constexpr u64 SunShadowPass = 0x84511486;        ///< Writes the shadow on the screen.

    static constexpr u32 MaxCascades = 4;

    /// From positions as a vertex shader puts them out to those in the shadow map.
    struct Viewport {
        std::array<float, 3> scale;
        std::array<float, 3> offset;
    };

    struct Images {
        vk::DescriptorImageInfo depth;
        vk::DescriptorImageInfo normal;
        vk::DescriptorImageInfo shadow_map;
        vk::DescriptorImageInfo velocity;
        vk::Extent2D size;
        vk::Extent2D shadow_map_size;
    };

    /// The constants of the game's passes.
    struct GameConstants {
        std::array<float, 52> pixel;   ///< Of the shadow pass, which works in view space.
        std::array<float, 16> vertex;  ///< Of its vertex shader.
        std::array<float, 16> to_view; ///< From the world, of the occlusion pass.
        std::array<float, 4> viewport; ///< Scale and offset of x, and of y.
    };

    using Draw = std::function<void(vk::CommandBuffer)>;
    using LoadCode = std::function<std::vector<u32>()>;

    explicit RayTracer(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler);
    ~RayTracer();

    /// Follows the settings. Without any kind of rays there is nothing to capture either.
    bool IsEnabled() const;
    bool TracesShadows() const;
    bool TracesOcclusion() const;

    /// Forgets the geometry of a cascade. The game is about to draw it anew.
    void StartCascade(u32 cascade);

    /// Repeats the draw that was just done, and keeps its triangles.
    void Capture(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code, u32 cascade,
                 bool has_holes, u32 num_vertices, const Viewport& viewport, const Draw& draw);

    /// The same for a draw of which only the GPU knows the size. Can't be within rendering that
    /// has recorded another one, see BeforeIndirect.
    void CaptureIndirect(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code,
                         u32 cascade, const Viewport& viewport, const Draw& draw);
    void BeforeIndirect();

    /// Traces a frame. Returns false when there is nothing to trace against yet.
    bool Trace(const Images& images, const GameConstants& constants);

    /// The results. They are in the general layout.
    vk::Image SunImage() const {
        return sun_image.image.image;
    }
    vk::Image OcclusionImage() const {
        return occlusion_image.image.image;
    }

private:
    struct OwnImage {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
    };

    /// Room for the vertices of some draws.
    struct Vertices {
        std::optional<VideoCore::UniqueBuffer> buffer;
        u32 capacity{};
        u32 used{}; ///< Goes on past the capacity, to know how much is needed.
    };

    enum Kind { Solid, WithHoles, Indirect, NumKinds };

    struct Structure {
        std::optional<VideoCore::UniqueBuffer> buffer;
        std::optional<VideoCore::UniqueBuffer> scratch;
        vk::UniqueAccelerationStructureKHR handle;
        vk::DeviceSize size{};
        vk::DeviceSize scratch_size{};
    };

    struct Cascade {
        std::array<Vertices, NumKinds> vertices;
        Structure structure;
        Viewport viewport{};
        bool is_drawn{};
        bool has_indirect{};
    };

    struct BuildGeometry {
        std::array<vk::AccelerationStructureGeometryKHR, NumKinds> geometries;
        std::array<vk::AccelerationStructureBuildRangeInfoKHR, NumKinds> ranges;
        u32 count{};
    };

    VideoCore::UniqueBuffer MakeBuffer(vk::DeviceSize size, vk::BufferUsageFlags usage,
                                       VideoCore::MemoryType type, void** mapped = nullptr);
    template <typename T>
    void Release(T&& object);
    void CreatePipelines();
    void CreateImages(vk::Extent2D size);
    vk::Pipeline CapturePipeline(const Vulkan::GraphicsPipeline& pipeline,
                                 const LoadCode& load_code);
    void Record(vk::Pipeline capture, Vertices& vertices, vk::DeviceSize offset, bool is_indirect,
                bool resumes, u32 cascade, const Draw& draw);
    void Barrier();
    bool BuildStructures(const GameConstants& constants);
    void Build(Structure& structure, vk::AccelerationStructureTypeKHR type,
               std::span<const vk::AccelerationStructureGeometryKHR> geometries,
               std::span<const vk::AccelerationStructureBuildRangeInfoKHR> ranges);
    void PrepareNextFrame();

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;

    std::unordered_map<const Vulkan::GraphicsPipeline*, vk::UniquePipeline> capture_pipelines;
    std::array<Cascade, MaxCascades> cascades;
    std::optional<VideoCore::UniqueBuffer> counters;      ///< Bytes of the indirect draws.
    std::optional<VideoCore::UniqueBuffer> read_counters; ///< Where the CPU can see them.
    const u32* counted{};
    std::optional<VideoCore::UniqueBuffer> instances;
    std::optional<VideoCore::UniqueBuffer> constants_buffer;
    Structure scene;

    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline trace_pipeline;
    vk::UniquePipeline temporal_pipeline;
    vk::UniquePipeline spatial_pipeline;

    vk::Extent2D size{};
    std::array<OwnImage, 2> history;
    std::array<OwnImage, 2> work;
    OwnImage sun_image;
    OwnImage occlusion_image;

    std::array<double, 16> previous_to_world{};
    std::array<float, 4> previous_eye{};
    u32 frame{};
    bool starts_over{true};
};

} // namespace Port
