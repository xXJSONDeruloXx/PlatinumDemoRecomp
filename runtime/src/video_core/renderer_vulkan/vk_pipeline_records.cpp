// SPDX-FileCopyrightText: Copyright 2026 PlatinumDemoRecomp
// SPDX-License-Identifier: GPL-2.0-or-later

// Makes the pipelines of the whole game before it starts.
//
// Which pipelines the game needs, and with which state, was recorded while playing it once. The
// record has no code of the game: that is taken from the player's own copy, where each shader is
// found by its hash. Whatever the record doesn't have is still translated when it is first used.

#include <chrono>
#include <cstdlib>
#include <fstream>

#include <SDL3/SDL_filesystem.h>
#include <zlib.h>

#include "common/logging/log.h"
#include "common/serdes.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "port/game_shaders.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"

namespace Vulkan {

using Shader::HwStage;
using Shader::SwStage;

namespace {

/// To be raised when the layout of anything below changes. Old records are useless then.
constexpr u32 RecordVersion = 1;

/// The file of records starts with this and the size of the rest before its compression.
constexpr std::array<char, 8> PackedMagic{'P', 'D', 'R', 'P', 'A', 'C', 'K', '1'};

struct RecordHeader {
    u32 version{RecordVersion};
    u32 key_size{sizeof(GraphicsPipelineKey)};
    u32 runtime_info_size{sizeof(Shader::RuntimeInfo)};
    u32 num_stages{};
    u32 is_compute{};
    u32 wants_clip_distance_emulation{};

    bool IsReadable() const {
        const RecordHeader current{};
        return version == current.version && key_size == current.key_size &&
               runtime_info_size == current.runtime_info_size;
    }
};

template <typename T>
void WriteList(Serialization::Writer& writer, const std::vector<T>& list) {
    writer.Write(static_cast<u32>(list.size()));
    if (!list.empty()) {
        writer.Write(list.data(), list.size() * sizeof(T));
    }
}

template <typename T>
void ReadList(Serialization::Reader& reader, std::vector<T>& list) {
    u32 size{};
    reader.Read(size);
    list.resize(size);
    if (size) {
        reader.Read(list.data(), size * sizeof(T));
    }
}

void WriteStage(Serialization::Writer& writer, const RecordedStage& stage) {
    writer.Write(stage.hash);
    Shader::RuntimeInfo runtime_info = stage.runtime_info;
    if (runtime_info.hw_stage == HwStage::Geometry) {
        runtime_info.hw.gs.vs_copy = {};
    }
    writer.Write(&runtime_info, sizeof(runtime_info));
    const auto& inputs = stage.inputs;
    writer.Write(&inputs.user_data, sizeof(inputs.user_data));
    WriteList(writer, inputs.flattened_ud_buf);
    writer.Write(static_cast<u32>(inputs.memory.size()));
    for (const auto& memory : inputs.memory) {
        writer.Write(memory.address);
        WriteList(writer, memory.bytes);
    }
    WriteList(writer, inputs.vertex_layout.attributes);
    writer.Write(inputs.vertex_layout.code_size);
    writer.Write(inputs.vertex_layout.vertex_offset_sgpr);
    writer.Write(inputs.vertex_layout.instance_offset_sgpr);
}

void ReadStage(Serialization::Reader& reader, RecordedStage& stage) {
    reader.Read(stage.hash);
    reader.Read(&stage.runtime_info, sizeof(stage.runtime_info));
    auto& inputs = stage.inputs;
    reader.Read(&inputs.user_data, sizeof(inputs.user_data));
    ReadList(reader, inputs.flattened_ud_buf);
    u32 num_memory{};
    reader.Read(num_memory);
    inputs.memory.resize(num_memory);
    for (auto& memory : inputs.memory) {
        reader.Read(memory.address);
        ReadList(reader, memory.bytes);
    }
    ReadList(reader, inputs.vertex_layout.attributes);
    reader.Read(inputs.vertex_layout.code_size);
    reader.Read(inputs.vertex_layout.vertex_offset_sgpr);
    reader.Read(inputs.vertex_layout.instance_offset_sgpr);
}

} // namespace

std::vector<u8> ReadRecords() {
    std::ifstream file{std::filesystem::path{SDL_GetBasePath()} / "pipelines.bin",
                       std::ios::binary | std::ios::ate};
    if (!file) {
        LOG_WARNING(Render_Vulkan, "pipelines.bin is missing: shaders are translated on first use");
        return {};
    }
    std::vector<u8> packed(static_cast<size_t>(file.tellg()));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(packed.data()), packed.size());

    constexpr size_t header_size = PackedMagic.size() + sizeof(u32);
    if (packed.size() < header_size ||
        std::memcmp(packed.data(), PackedMagic.data(), PackedMagic.size()) != 0) {
        LOG_ERROR(Render_Vulkan, "pipelines.bin is damaged");
        return {};
    }
    u32 size;
    std::memcpy(&size, packed.data() + PackedMagic.size(), sizeof(size));
    std::vector<u8> records(size);
    uLongf unpacked_size = size;
    if (uncompress(records.data(), &unpacked_size, packed.data() + header_size,
                   static_cast<uLong>(packed.size() - header_size)) != Z_OK) {
        LOG_ERROR(Render_Vulkan, "pipelines.bin is damaged");
        return {};
    }
    records.resize(unpacked_size);
    return records;
}

void PipelineCache::RecordPipeline(bool is_compute) {
    static std::ofstream file = [] {
        const char* path = std::getenv("PLATINUM_RECORD_PIPELINES");
        return path ? std::ofstream{path, std::ios::binary | std::ios::app} : std::ofstream{};
    }();
    if (!file.is_open()) {
        return;
    }

    RecordHeader header{};
    header.is_compute = is_compute;
    header.wants_clip_distance_emulation =
        !is_compute && runtime_infos[u32(SwStage::Fragment)].hw.fs.clip_distance_emulation;

    Serialization::Archive stages;
    Serialization::Writer stage_writer{stages};
    for (u32 i = 0; i < (is_compute ? 1 : MaxShaderStages); ++i) {
        if (!infos[i]) {
            continue;
        }
        Shader::Info info = *infos[i];
        RecordedStage stage{
            .hash = info.pgm_hash,
            .runtime_info = runtime_infos[u32(info.sw_stage)],
        };
        std::ranges::copy(info.user_data, stage.inputs.user_data.begin());
        stage.inputs.flattened_ud_buf = info.flattened_ud_buf;
        // This reads everything that a translation needs once more.
        info.recorded = &stage.inputs;
        const Shader::StageSpecialization specialization{info, stage.runtime_info, profile, {}};
        WriteStage(stage_writer, stage);
        ++header.num_stages;
    }

    Serialization::Archive record;
    Serialization::Writer writer{record};
    writer.Write(header);
    if (!is_compute) {
        graphics_key.Serialize(record);
    }
    const u32 size = static_cast<u32>(record.SizeBytes() + stages.SizeBytes());
    file.write(reinterpret_cast<const char*>(&size), sizeof(size));
    for (auto* part : {&record, &stages}) {
        const std::vector<u8> bytes = part->TakeOff();
        file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    file.flush();
}

bool PipelineCache::ReplayPipelines(std::span<const u8> records, const Progress& progress) {
    const auto begin = std::chrono::steady_clock::now();
    auto* mounts = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const Port::GameShaders shaders{mounts->GetHostPath("/app0")};

    std::vector<std::span<const u8>> parts;
    for (size_t offset = 0; offset + sizeof(u32) <= records.size();) {
        u32 size;
        std::memcpy(&size, records.data() + offset, sizeof(size));
        offset += sizeof(size);
        if (offset + size > records.size()) {
            break;
        }
        parts.push_back(records.subspan(offset, size));
        offset += size;
    }

    u32 num_done{};
    u32 num_made{};
    u32 num_known{};
    u32 num_skipped{};
    for (const auto part : parts) {
        if (!progress(num_done++, static_cast<u32>(parts.size()))) {
            return false;
        }
        Serialization::Archive record{std::vector<u8>{part.begin(), part.end()}};
        switch (ReplayPipeline(record, shaders)) {
        case ReplayResult::Made:
            ++num_made;
            break;
        case ReplayResult::Known:
            ++num_known;
            break;
        case ReplayResult::Skipped:
            ++num_skipped;
            break;
        }
    }
    const std::chrono::duration<double> time = std::chrono::steady_clock::now() - begin;
    LOG_INFO(Render_Vulkan, "Made {} pipelines in {:.1f} s ({} known, {} skipped)", num_made,
             time.count(), num_known, num_skipped);
    return true;
}

PipelineCache::ReplayResult PipelineCache::ReplayPipeline(Serialization::Archive& record,
                                                          const Port::GameShaders& shaders) {
    Serialization::Reader reader{record};
    RecordHeader header{};
    reader.Read(header);
    if (!header.IsReadable()) {
        return ReplayResult::Skipped;
    }
    if (!header.is_compute) {
        graphics_key.Deserialize(record);
    }
    const bool emulate_clip_distance =
        header.wants_clip_distance_emulation && profile.needs_clip_distance_emulation;
    boost::container::static_vector<RecordedStage, MaxShaderStages> stages;
    for (u32 i = 0; i < header.num_stages; ++i) {
        auto& stage = stages.emplace_back(RecordedStage{});
        ReadStage(reader, stage);
        stage.code = shaders.Find(stage.hash);
        if (stage.code.empty()) {
            return ReplayResult::Skipped;
        }
        // Some of the state depends on the graphics card.
        auto& hw = stage.runtime_info.hw;
        switch (stage.runtime_info.hw_stage) {
        case HwStage::Geometry:
            hw.gs.vs_copy = shaders.Find(hw.gs.vs_copy_hash);
            if (hw.gs.vs_copy.empty()) {
                return ReplayResult::Skipped;
            }
            break;
        case HwStage::Vertex:
            hw.vs.emulate_depth_negative_one_to_one =
                !instance.IsDepthClipControlSupported() &&
                graphics_key.clip_space == AmdGpu::ClipSpace::MinusWToW;
            break;
        case HwStage::Fragment:
            hw.fs.clip_distance_emulation = emulate_clip_distance;
            break;
        default:
            break;
        }
    }

    infos.fill(nullptr);
    modules.fill(nullptr);
    fetch_shader = nullptr;
    runtime_infos[u32(SwStage::Fragment)].hw.fs.clip_distance_emulation = emulate_clip_distance;

    Shader::Backend::Bindings binding{};
    for (const auto& stage : stages) {
        const auto sw_stage = stage.runtime_info.sw_stage;
        const Shader::ShaderParams params{
            .user_data = stage.inputs.user_data,
            .code = stage.code,
            .hash = stage.hash,
        };
        const u32 index = header.is_compute ? 0 : u32(sw_stage);
        u64 hash;
        std::tie(infos[index], modules[index], hash) =
            GetProgram(stage.runtime_info.hw_stage, sw_stage, params, binding, &stage);
        if (header.is_compute) {
            compute_key.value = hash;
        } else {
            graphics_key.stage_hashes[index] = hash;
        }
    }

    bool is_new;
    if (header.is_compute) {
        is_new = FindOrMakeComputePipeline().second;
    } else {
        graphics_key.vertex_buffer_formats.fill({});
        SetVertexFormats();
        is_new = FindOrMakeGraphicsPipeline().second;
    }

    // The programs stay, but the record is about to go.
    for (const auto& stage : stages) {
        auto& info = program_cache.at(stage.hash)->info;
        info.replayed = nullptr;
        info.user_data = {};
    }
    infos.fill(nullptr);
    modules.fill(nullptr);
    fetch_shader = nullptr;
    return is_new ? ReplayResult::Made : ReplayResult::Known;
}

} // namespace Vulkan
