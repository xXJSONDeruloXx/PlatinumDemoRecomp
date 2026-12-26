// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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

/// Traces the shadows of the sun and the lamps, ambient occlusion, reflections and bounced light in
/// place of the game's own.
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
///
/// The positions don't tell what a mesh looks like, which reflections and bounced light need. But
/// whatever is on the screen has been lit by the game already. So its color is kept for each
/// triangle, and that is what a ray sees of it when it no longer is on the screen. The same mesh
/// has the same indices in every frame, and that is how it is found again. Grass and ferns are put
/// together anew by the GPU in each frame, and are found by where they are.
///
/// The color of the material and how much it glows are kept as well. With path tracing, everything
/// that a ray hits is lit there and then. The materials that are seen directly stay those of the
/// game: it gets the light of the surroundings, the shadows and what is mirrored from the rays, and
/// does the rest as usual.
///
/// A few objects cast no shadow, like the crystals, or are too far away for it. These come from the
/// draws into the picture. They are kept once they have stood still for some frames, because the
/// game doesn't draw them when they aren't on the screen.
class RayTracer {
public:
    // Hashes of the game's pixel shaders.
    static constexpr u64 OcclusionPass = 0x4d3eba80;        ///< Reads normals and velocity.
    static constexpr u64 OcclusionUpsamplePass = 0xa9c6d929; ///< Writes the final occlusion.
    static constexpr u64 SunShadowPass = 0x84511486;        ///< Writes the shadow on the screen.
    static constexpr u64 ReflectionPass = 0x1ba00ded;       ///< On what is wet or polished.
    static constexpr u64 ReflectionUpsamplePass = 0xc7f21fea; ///< Makes them as large as the scene.
    static constexpr u64 WaterReflectionPass = 0x923701f1;
    static constexpr u64 AmbientPass = 0x672ccef4; ///< Light of the surroundings, from probes.
    static constexpr u64 SunPass = 0xa56a2760;     ///< Light of the sun.
    static constexpr u64 AmbientReflectionPass = 0x168f4026;
    static constexpr u64 LampMaskPass = 0xb021fe0d; ///< Comes before all others that read lamps.
    static constexpr u64 LampPass = 0x7f99f393;     ///< Light of the lamps that shine to all sides.
    static constexpr u64 SpotLampPass = 0x1cb6ef5a; ///< Light of the others.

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
        VAddr shadow_map_address;
    };

    struct ReflectionImages {
        vk::DescriptorImageInfo depth;
        vk::DescriptorImageInfo normal;
        vk::DescriptorImageInfo shadow_map;
        vk::DescriptorImageInfo lit;  ///< The last frame, moved to where things are now.
        vk::DescriptorImageInfo game; ///< The reflections that the game found.
        vk::DescriptorImageInfo mask; ///< Where they may be. For water, how far the ground is.
        vk::Extent2D size;            ///< Of the reflections.
        float far_distance;           ///< Unit of that distance. Zero for the other pass.
    };

    struct SurfaceImages {
        vk::DescriptorImageInfo depth;
        vk::DescriptorImageInfo normal;
        vk::DescriptorImageInfo albedo;
        vk::DescriptorImageInfo material;
        vk::DescriptorImageInfo game; ///< What the light is added to.
        vk::Extent2D size;
    };

    /// The constants of the game's passes.
    struct GameConstants {
        std::array<float, 52> pixel;   ///< Of the shadow pass, which works in view space.
        std::array<float, 16> vertex;  ///< Of its vertex shader.
        std::array<float, 16> to_view; ///< From the world, of the occlusion pass.
        std::array<float, 4> viewport; ///< Scale and offset of x, and of y.
    };

    /// Something solid that the game draws into the picture.
    struct SeenObject {
        u64 mesh;             ///< As in Capture.
        VAddr indices;        ///< When something else is there, the object is gone.
        u32 size_of_indices;
        u32 num_vertices;
        std::array<float, 32> camera;    ///< To the screen from the view, and to that from the world.
        std::array<float, 16> placement; ///< In the world.
    };

    using Draw = std::function<void(vk::CommandBuffer)>;
    using LoadCode = std::function<std::vector<u32>()>;

    explicit RayTracer(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler);
    ~RayTracer();

    /// Follows the settings. Without any kind of rays there is nothing to capture either.
    bool IsEnabled() const;
    bool TracesShadows() const;
    bool TracesOcclusion() const;
    bool TracesReflections() const;
    bool TracesBounces() const;
    bool TracesPaths() const;

    /// Tells that the game is about to draw a layer of a shadow map. The game often moves its maps
    /// in memory, so which of them is the one of the sun is known for sure only in Trace. Until then
    /// it is the one with several layers, or the one at the last known place.
    void StartShadowMap(VAddr map, u32 cascade);
    bool IsCapturing(VAddr map) const {
        return map == shadow_map && map != 0;
    }
    /// Forgets what was captured, when it isn't the map of the sun.
    void DropShadowMap();

    /// Has to come before the first pass of a picture that uses the results.
    void StartPicture(bool stays_noisy) {
        is_noisy = stays_noisy;
        has_guides = false;
        has_large_reflections = false;
        has_scene = false;
        has_surface = false;
        glow_picture.is_new = false;
        before_lamps.is_new = false;
    }

    /// Tells how a cascade is seen: to the screen from the view, and to that from the world.
    void SetCamera(u32 cascade, const std::array<float, 32>& camera);
    bool HasCamera(u32 cascade) const {
        return cascade >= MaxCascades || cascades[cascade].has_camera;
    }

    /// Repeats the draw that was just done, and keeps its triangles. Draws of the same mesh have the
    /// same number, or zero when nothing is known of it.
    void Capture(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code, u32 cascade,
                 bool has_holes, u32 num_vertices, u64 mesh, const Viewport& viewport,
                 const Draw& draw);

    /// The same for a draw of which only the GPU knows the size. Can't be within rendering that
    /// has recorded another one, see BeforeIndirect.
    void CaptureIndirect(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code,
                         u32 cascade, const Viewport& viewport, const Draw& draw);
    void BeforeIndirect(u32 cascade);

    /// Takes note of an object that is drawn into the picture. When it is worth keeping, its draw
    /// is repeated. Ends rendering then.
    void See(const Vulkan::GraphicsPipeline& pipeline, const LoadCode& load_code,
             const SeenObject& object, const Draw& draw);

    /// Forgets the objects in this memory. Has to come before the memory is gone.
    void UnmapMemory(VAddr address, u64 size);

    /// Traces a frame. Returns false when there is nothing to trace against yet.
    bool Trace(const Images& images, const GameConstants& constants);

    /// Traces what a reflection pass of the game has missed, against the geometry of the last call
    /// of Trace. Returns the result in the general layout, or nothing when there is none.
    vk::Image Reflect(const ReflectionImages& images);

    /// Those of paths, and those in a noisy picture, are as large as the scene at once and take the
    /// place of what the game makes of the small ones. Its filter would lose the light that only few
    /// rays find.
    bool MakesLargeReflections() const {
        return is_noisy || TracesPaths();
    }
    vk::Image LargeReflections() const {
        return has_large_reflections && IsEnabled() ? reflections[0].image.image : vk::Image{};
    }

    /// Has to come before a pass that adds light to the picture.
    void KeepPicture(vk::Image picture, vk::Extent2D size, vk::Format format);

    /// Adds the light that bounced off something in the last call of Trace, and learns the light of
    /// the surroundings. Returns the same.
    vk::Image AddBounces(const SurfaceImages& images);

    /// Takes away the light of the lamps that something is in the way of. Returns the same.
    vk::Image ShadeLamps(const vk::DescriptorImageInfo& game, vk::Extent2D size);

    /// Takes over the lamps of the game, which it has in view space. Those that shine to all sides
    /// and the others come one after the other, the latter in time for the next frame.
    void SetLamps(std::span<const float> values, bool are_spots,
                  const std::array<float, 16>& to_view);

    /// Whether something else takes the noise out of this picture.
    bool IsNoisy() const {
        return is_noisy;
    }
    /// What the surfaces in this picture are like, for Upscaler::KeepGuides. Nothing when nobody
    /// needs it.
    std::optional<std::array<vk::Image, 3>> Guides() const;
    vk::Extent2D Size() const {
        return size;
    }

    /// The results. They are in the general layout.
    vk::Image SunImage() const {
        return sun_image.image.image;
    }
    /// What the game lights the picture with. Colors that were seen in another light are kept
    /// relative to that. Only the GPU knows the exposure.
    void SetLight(const std::array<float, 3>& sun, vk::Buffer exposure, vk::DeviceSize offset);

    /// What the game reflects where nothing else is, and what it multiplies that with. Has to be
    /// given anew for every frame.
    void SetSky(const vk::DescriptorImageInfo& cube, const std::array<float, 3>& color) {
        sky_image = cube;
        sky_color = color;
    }

    /// The same picture in another format. It is in the general layout until the next one.
    vk::Image Convert(vk::Image from, vk::Extent2D size, vk::Format format);

    vk::Image OcclusionImage() const {
        return occlusion_image.image.image;
    }

private:
    struct OwnImage {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
    };

    /// Sun and occlusion in one, and bounced light in the other.
    struct Signal {
        OwnImage main;
        OwnImage bounces;
    };

    /// Room for the vertices of some draws.
    struct Vertices {
        std::optional<VideoCore::UniqueBuffer> buffer;
        u32 capacity{};
        u32 used{}; ///< Goes on past the capacity, to know how much is needed.
    };

    enum Kind { Solid, WithHoles, Indirect, NumKinds };

    /// A draw among the triangles of a geometry.
    struct DrawnMesh {
        u32 first_triangle;
        u32 colors; ///< Where they start. Zero for none.
    };

    struct Structure {
        std::optional<VideoCore::UniqueBuffer> buffer;
        std::optional<VideoCore::UniqueBuffer> scratch;
        vk::UniqueAccelerationStructureKHR handle;
        vk::DeviceSize size{};
        vk::DeviceSize scratch_size{};
    };

    struct Cascade {
        std::array<Vertices, NumKinds> vertices;
        std::array<Vertices, NumKinds> built; ///< The rays look up what they hit here.
        std::array<std::vector<DrawnMesh>, NumKinds> meshes;
        Structure structure;
        Viewport viewport{};
        std::array<float, 12> to_world{}; ///< From what the vertex shaders put out.
        bool has_camera{};
        bool is_drawn{};
        bool has_indirect{};
        bool has_old_indirect{}; ///< Triangles that have to be cleared first.
    };

    /// An object that isn't in the shadow map.
    struct Object {
        u64 mesh{};
        u64 colors_key{};
        VAddr indices{};
        u32 size_of_indices{};
        u64 fingerprint{}; ///< Of the indices.
        std::array<float, 3> place{};
        u32 last_seen{};
        u32 times_seen{};
        u32 num_vertices{};
        std::array<float, 12> to_world{};
        std::optional<VideoCore::UniqueBuffer> positions;
        Structure structure;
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
    void CreateImage(OwnImage& own, vk::Extent2D size, vk::Format format, const char* name);
    void CreateImages(vk::Extent2D size, bool has_bounces);
    void MakeGuides();
    void AddTo(vk::Pipeline pipeline, std::span<const vk::WriteDescriptorSet> writes);
    u32 FindColors(u64 mesh, u32 num_triangles);
    void StartCascade(u32 cascade);
    vk::Pipeline CapturePipeline(const Vulkan::GraphicsPipeline& pipeline,
                                 const LoadCode& load_code);
    void Record(vk::Pipeline capture, Vertices& vertices, vk::DeviceSize offset, bool is_indirect,
                bool resumes, u32 cascade, const Draw& draw);
    void Barrier();
    bool BuildStructures(const GameConstants& constants);
    void Remove(Object&& object);
    void ForgetObjects();
    void BuildObjects();
    void Build(Structure& structure, vk::AccelerationStructureTypeKHR type,
               std::span<const vk::AccelerationStructureGeometryKHR> geometries,
               std::span<const vk::AccelerationStructureBuildRangeInfoKHR> ranges);
    void PrepareNextFrame();
    void FilterReflections(const ReflectionImages& images);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;

    std::unordered_map<const Vulkan::GraphicsPipeline*, vk::UniquePipeline> capture_pipelines;
    std::array<Cascade, MaxCascades> cascades;
    VAddr shadow_map{}; ///< That is captured now.
    VAddr sun_map{};    ///< That was the one of the sun in the last frame.
    u32 num_started{};
    std::optional<VideoCore::UniqueBuffer> counters;      ///< Bytes of the indirect draws.
    std::optional<VideoCore::UniqueBuffer> read_counters; ///< Where the CPU can see them.
    const u32* counted{};
    std::optional<VideoCore::UniqueBuffer> instances;
    std::optional<VideoCore::UniqueBuffer> constants_buffer;
    std::unordered_map<u64, Object> objects;
    std::vector<Object> forgotten;   ///< The rays of this frame may still go through them.
    std::unordered_set<u64> casters; ///< The meshes that this frame has in the shadow map.
    std::unordered_set<u64> previous_casters;
    u32 num_object_vertices{};
    struct NewObject {
        u64 mesh;
        std::array<float, 3> place;
    };
    std::vector<NewObject> new_objects; ///< In this frame.
    Structure scene;
    bool has_scene{}; ///< Whether it is that of this frame.

    std::optional<VideoCore::UniqueBuffer> mesh_lists;
    std::vector<u32> mesh_list;
    std::optional<VideoCore::UniqueBuffer> colors;
    std::optional<VideoCore::UniqueBuffer> lamps_buffer;
    std::unordered_map<u64, u32> mesh_colors;
    u32 num_colors{};
    bool has_learned{};

    struct Lamp {
        std::array<float, 4> place; ///< And its size.
        std::array<float, 4> color; ///< And how far it reaches.
        std::array<float, 4> more;  ///< How it fades, radius, whether it has shadows, cone.
        std::array<float, 4> direction;
    };
    struct Lamps {
        std::vector<Lamp> list;
        u32 frame{};
    };
    std::array<Lamps, 2> lamps; ///< The spots come last.

    vk::DescriptorImageInfo sky_image{};
    std::array<float, 3> sky_color{};
    vk::UniqueSampler sampler;

    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline trace_pipeline;
    vk::UniquePipeline temporal_pipeline;
    vk::UniquePipeline spatial_pipeline;
    vk::UniquePipeline learn_pipeline;
    vk::UniquePipeline reflect_pipeline;
    vk::UniquePipeline mirrors_pipeline;
    vk::UniquePipeline add_pipeline;
    vk::UniquePipeline lamps_pipeline;
    vk::UniquePipeline place_pipeline;
    vk::UniquePipeline guides_pipeline;

    vk::Extent2D size{};
    bool has_bounces{};
    std::array<Signal, 2> history;
    std::array<Signal, 2> work;
    Signal raw; ///< With its noise. Only there when something else takes that out.
    bool has_raw{};
    std::array<OwnImage, 3> guides;
    vk::Extent2D guides_size{};
    bool is_noisy{};
    bool has_guides{};
    bool has_large_reflections{};
    std::array<OwnImage, 2> reflection_history; ///< Of paths, when nothing else takes out the noise.
    vk::Extent2D reflection_history_size{};
    u32 reflection_history_frame{};
    vk::DescriptorImageInfo velocity{}; ///< Of this frame.
    OwnImage lit_image; ///< With the bounced light, or without that of hidden lamps.

    struct KeptPicture {
        OwnImage own;
        vk::Extent2D size;
        vk::Format format;
        bool is_new{}; ///< Whether it is of this frame.
    };
    KeptPicture glow_picture; ///< What glows, before there is any light.
    KeptPicture before_lamps;
    SurfaceImages surface{};
    bool has_surface{};

    struct Converted {
        OwnImage own;
        vk::Extent2D size;
        vk::Format format;
    };
    std::array<Converted, 3> converted; ///< The light, and what two kinds of surfaces reflect.
    OwnImage sun_image;
    OwnImage occlusion_image;
    std::array<OwnImage, 2> reflections; ///< Those of water come last.
    std::array<vk::Extent2D, 2> reflection_sizes{};

    std::array<double, 16> previous_to_world{};
    std::array<float, 4> previous_eye{};
    u32 frame{};
    bool starts_over{true};
};

} // namespace Port
