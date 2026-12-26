// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/recursive_lock.h"
#include "common/sx_lock.h"
#include "port/button_icons.h"
#include "port/ray_tracer.h"
#include "port/upscaler.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {

class GraphicsPipeline;
class Runtime;

class Rasterizer {
public:
    explicit Rasterizer(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                        AmdGpu::Liverpool* liverpool);
    ~Rasterizer();

    [[nodiscard]] Scheduler& GetScheduler() noexcept {
        return scheduler;
    }

    [[nodiscard]] Runtime& GetRuntime() noexcept {
        return runtime;
    }

    [[nodiscard]] VideoCore::BufferCache& GetBufferCache() noexcept {
        return buffer_cache;
    }

    [[nodiscard]] VideoCore::TextureCache& GetTextureCache() noexcept {
        return texture_cache;
    }

    void Draw(bool is_indexed, u32 index_offset = 0);
    void DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 size, u32 max_count,
                      VAddr count_address, u16 vertex_sgpr_offset, u16 instance_sgpr_offset);

    void DispatchDirect();
    void DispatchIndirect(VAddr address, u32 offset, u32 size);

    void ScopeMarker(fmt::string_view fmt, fmt::format_args args, auto&& func) {
        if (host_markers_enabled) {
            ScopeMarkerBegin(fmt::vformat(fmt, args));
            func();
            ScopeMarkerEnd();
        } else {
            func();
        }
    }

    void ScopeMarkerBegin(const std::string_view& str, bool from_guest = false);
    void ScopeMarkerEnd(bool from_guest = false);
    void ScopedMarkerInsert(const std::string_view& str, bool from_guest = false);
    void ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                 bool from_guest = false);

    void FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds);
    void CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds);
    u32 ReadDataFromGds(u32 gsd_offset);
    bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool ReadMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool IsMapped(VAddr addr, u64 size);
    u64 MappedSize(VAddr addr, u64 size);
    void MapMemory(VAddr addr, u64 size);
    void RegisterMemory(VAddr addr, u64 size);
    void UnmapMemory(VAddr addr, u64 size);

    u64 Flush();
    void Finish();
    void OnSubmit();
    void OnFence();

    PipelineCache& GetPipelineCache() {
        return pipeline_cache;
    }

    template <typename Func>
    void ForEachMappedRangeInRange(VAddr addr, u64 size, Func&& func) {
        const auto range = decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
        Common::RecursiveSharedLock lock{mapped_ranges_mutex};
        const auto [begin, end] = mapped_ranges.equal_range(range);
        for (auto it = begin; it != end; ++it) {
            func(*it & range);
        }
    }

    std::thread::id GetGpuCommandProcessorThread();
#ifdef __linux__
    u32 GetGpuCommandProcessorThreadId();
#endif

private:
    void PrepareRenderState(const GraphicsPipeline* pipeline);
    RenderState BeginRendering(const GraphicsPipeline* pipeline);
    void Resolve();
    void DepthStencilCopy(bool is_depth, bool is_stencil);
    void EliminateFastClear();

    void UpdateDynamicState(const GraphicsPipeline* pipeline, bool is_indexed) const;
    void UpdateViewportScissorState() const;
    void UpdateDepthStencilState() const;
    void UpdatePrimitiveState(bool is_indexed) const;
    void UpdateRasterizationState() const;
    void UpdateColorBlendingState(const GraphicsPipeline* pipeline) const;

    bool FilterDraw();

    void BindBuffers(const Shader::Info& stage, Shader::Backend::Bindings& binding,
                     Shader::PushData& push_data);
    void PrepareTextures(const Shader::Info& stage, Shader::Backend::Bindings& binding,
                         u32& num_images);
    void BindTextures(u32 num_images);
    bool BindResources(const Pipeline* pipeline);

    /// Lets the upscaler take part in the draws it cares about. Returns true when it replaced this
    /// one.
    bool ApplyUpscaler(const GraphicsPipeline* pipeline);

    /// Traces rays where the game would draw the shadow of the sun. Returns true when that replaced
    /// this draw.
    bool ApplyRayTracer(const GraphicsPipeline* pipeline);
    void ShowLamps(const Shader::Info& fragment, u32 index, bool are_spots);
    void KeepPicture();
    void KeepSky(const Shader::Info& fragment);

    /// Adds what isn't on the screen to the reflections that this draw has made.
    void ApplyTracedReflections(const GraphicsPipeline* pipeline, const RenderState& state);

    /// Adds traced light to the light of the surroundings that this draw has made.
    void ApplyBouncedLight(const GraphicsPipeline* pipeline, const RenderState& state);

    /// Shows the ray tracer a solid object that this draw puts into the picture.
    void ShowToRays(const GraphicsPipeline* pipeline, u32 index_offset,
                    const Port::RayTracer::Draw& draw);

    /// Tells the ray tracer about the light that the game just drew the sun with.
    void ShowSun(const GraphicsPipeline* pipeline);

    /// Puts a picture of the ray tracer in the place of the first render target.
    void ReplaceTarget(vk::Image from);

    /// Shows a draw to the ray tracer, after it was done with this state. The number of vertices is
    /// missing when only the GPU knows it.
    void CaptureForRays(const GraphicsPipeline* pipeline, const RenderState& state,
                        std::optional<u32> num_vertices, const Port::RayTracer::Draw& draw);

    void BindVertexBuffers(const GraphicsPipeline* pipeline);
    void BindIndexBuffer(u32 index_offset = 0, bool is_indirect = false);

    /// The layout of the depth target of this draw. It may be bound as a texture too.
    vk::ImageLayout DepthTargetLayout(const VideoCore::Image& image) const;

    void ResetBindings(bool is_compute);

    void FlushPeriodically();

    bool IsComputeMetaClear(const Pipeline* pipeline);
    bool IsComputeImageCopy(const Pipeline* pipeline);
    bool IsComputeImageClear(const Pipeline* pipeline);

private:
    friend class VideoCore::BufferCache;

    const Instance& instance;
    Scheduler& scheduler;
    Runtime& runtime;
    VideoCore::PageManager page_manager;
    VideoCore::BufferCache buffer_cache;
    VideoCore::TextureCache texture_cache;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    boost::icl::interval_set<VAddr> mapped_ranges;
    Common::SxLock mapped_ranges_mutex;
    PipelineCache pipeline_cache;
    Port::ButtonIcons button_icons;
    Port::Upscaler upscaler;
    vk::ImageView upscaled_scene{};
    u64 upscaled_from{}; ///< The uid of the image that the upscaled scene stands in for.
    Port::RayTracer ray_tracer;
    vk::DescriptorImageInfo normals{};  ///< What the game's occlusion pass read in this frame.
    vk::DescriptorImageInfo velocity{};
    std::array<float, 16> world_to_view{};
    VideoCore::ImageId occlusion_id{};  ///< And where it went.
    std::optional<u64> sun_shadow_map{}; ///< The uid of the image.
    VideoCore::ImageId sun_shadow_map_id{};
    vk::DescriptorImageInfo sun_shadow_map_info{};
    struct Sky {
        VideoCore::ImageId id{};
        u64 uid{};
        vk::DescriptorImageInfo info{};
        std::array<float, 3> color{};
    } sky;
    const bool host_markers_enabled;
    const bool guest_markers_enabled;
    const u32 submit_draw_interval;
    u64 last_submit_tick{};
    u32 draws_since_submit{};

    struct ImageBinding {
        VideoCore::ImageId image_id;
        VideoCore::TextureCache::ImageDesc desc;
    };
    std::array<ImageBinding, Shader::NUM_IMAGE_BINDINGS> image_bindings;

    struct StageImageWrites {
        u32 first_image_binding;
        u32 first_set_write;
        u32 num_set_writes;
    };
    boost::container::static_vector<StageImageWrites, Shader::MaxStageTypes> stage_image_writes;

    std::array<ImageBinding, AmdGpu::NUM_COLOR_BUFFERS> cb_descs;
    ImageBinding db_desc;

    boost::container::static_vector<vk::DescriptorImageInfo, Shader::NUM_IMAGE_BINDINGS> image_infos;
    boost::container::static_vector<vk::DescriptorBufferInfo, Shader::NUM_BUFFERS> buffer_infos;

    struct BoundBuffer {
        const VideoCore::Buffer* buffer;
        u64 offset;
        u32 size;
        vk::AccessFlags2 src_access;
    };
    std::vector<BoundBuffer> bound_buffers;
    std::vector<VideoCore::ImageId> bound_images;

    u32 set_write_index{};
    Pipeline::DescriptorWrites set_writes;
    Shader::PushData push_data;

    bool attachment_feedback_loop{};
    bool needs_barrier{};
};

} // namespace Vulkan
