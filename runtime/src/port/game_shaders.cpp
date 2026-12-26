// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

#include <zlib.h>

#include "common/logging/log.h"
#include "core/libraries/gnmdriver/gnmdriver.h"
#include "port/game_shaders.h"
#include "video_core/amdgpu/regs_shader.h"

namespace Port {

namespace {

using Code = std::unordered_map<u64, std::vector<u32>>;

/// An archive starts with this, followed by a table with an entry for each file.
struct ArchiveHeader {
    std::array<char, 4> magic;
    u32 version;
    u32 num_files;
    u32 unknown;
    u32 table;
};

struct ArchiveEntry {
    u64 hash;
    u32 size;
    u32 stored_size;
    u32 flags;
    u32 uri;
    u64 offset;
    u32 path;
    u32 unknown;
};
static_assert(sizeof(ArchiveEntry) == 40);

constexpr u32 IsCompressed = 2;

template <typename T>
T ReadAt(std::span<const u8> data, size_t offset) {
    T value{};
    if (offset + sizeof(T) <= data.size()) {
        std::memcpy(&value, data.data() + offset, sizeof(T));
    }
    return value;
}

/// Finds shaders by the header behind their code. They start with an instruction that tells how far
/// away the header is.
void Collect(std::span<const u8> data, Code& shaders) {
    constexpr u32 start_token = 0xbeeb03ff;
    const auto& signature = AmdGpu::BinaryInfo::signature_ref;
    for (auto it = data.begin();; ++it) {
        it = std::search(it, data.end(), std::boyer_moore_horspool_searcher(signature.begin(),
                                                                           signature.end()));
        if (it == data.end()) {
            return;
        }
        const size_t header = it - data.begin();
        const auto info = ReadAt<AmdGpu::BinaryInfo>(data, header);
        for (size_t distance = 8; distance <= header; distance += 4) {
            const size_t start = header - distance;
            const auto words = ReadAt<std::array<u32, 2>>(data, start);
            if (words[0] == start_token && (u64{words[1]} + 1) * 8 == distance) {
                if (info.length <= distance) {
                    std::vector<u32> code(info.length / sizeof(u32));
                    std::memcpy(code.data(), data.data() + start, code.size() * sizeof(u32));
                    shaders.try_emplace(info.shader_hash, std::move(code));
                }
                break;
            }
        }
    }
}

/// Files are compressed in chunks, each at a multiple of four bytes.
std::vector<u8> Unpack(const std::vector<u8>& stored, const ArchiveEntry& entry) {
    if (!(entry.flags & IsCompressed)) {
        return stored;
    }
    std::vector<u8> out(entry.size);
    size_t from = 0;
    size_t to = 0;
    while (to < out.size()) {
        const auto [packed, plain] = ReadAt<std::array<u32, 2>>(stored, from);
        from += 8;
        uLongf size = static_cast<uLongf>(out.size() - to);
        if (!packed || from + packed > stored.size() ||
            uncompress(out.data() + to, &size, stored.data() + from, packed) != Z_OK || !size) {
            return {};
        }
        to += size;
        from = (from + packed + 3) & ~size_t{3};
    }
    return out;
}

void CollectFromArchive(const std::filesystem::path& path, Code& shaders) {
    std::ifstream file{path, std::ios::binary};
    ArchiveHeader header{};
    file.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!file || std::string_view{header.magic.data(), 4} != "CRAF" || !header.num_files) {
        return;
    }
    std::vector<ArchiveEntry> entries(header.num_files);
    file.seekg(header.table);
    file.read(reinterpret_cast<char*>(entries.data()), entries.size() * sizeof(ArchiveEntry));
    const auto [first, last] = std::ranges::minmax(entries, {}, &ArchiveEntry::path);
    std::vector<char> paths(last.path - first.path + 512);
    file.seekg(first.path);
    file.read(paths.data(), paths.size() - 1);
    file.clear();

    std::vector<u8> stored;
    for (const auto& entry : entries) {
        const std::string_view name{paths.data() + (entry.path - first.path)};
        if (!name.ends_with(".sb") || !entry.size) {
            continue;
        }
        stored.resize(entry.stored_size);
        file.seekg(entry.offset);
        file.read(reinterpret_cast<char*>(stored.data()), stored.size());
        if (!file) {
            file.clear();
            continue;
        }
        Collect(Unpack(stored, entry), shaders);
    }
}

void CollectFromExecutable(const std::filesystem::path& path, Code& shaders) {
    std::ifstream file{path, std::ios::binary | std::ios::ate};
    if (!file) {
        return;
    }
    std::vector<u8> data(static_cast<size_t>(file.tellg()));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(data.data()), data.size());
    Collect(data, shaders);
}

} // namespace

GameShaders::GameShaders(const std::filesystem::path& game) {
    std::vector<std::filesystem::path> files;
    std::error_code error;
    for (const auto& entry : std::filesystem::recursive_directory_iterator{game, error}) {
        if (entry.path().extension() == ".earc" || entry.path().filename() == "eboot.bin") {
            files.push_back(entry.path());
        }
    }

    std::mutex mutex;
    std::atomic<size_t> next{};
    std::vector<std::jthread> workers;
    for (u32 i = 0; i < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u); ++i) {
        workers.emplace_back([&] {
            Code found;
            for (size_t index; (index = next++) < files.size();) {
                if (files[index].extension() == ".earc") {
                    CollectFromArchive(files[index], found);
                } else {
                    CollectFromExecutable(files[index], found);
                }
            }
            std::scoped_lock lock{mutex};
            shaders.merge(found);
        });
    }
    workers.clear();
    for (const auto shader : Libraries::GnmDriver::EmbeddedShaders()) {
        Collect({reinterpret_cast<const u8*>(shader.data()), shader.size_bytes()}, shaders);
    }
    LOG_INFO(Loader, "Found {} shaders in {} files of the game", shaders.size(), files.size());
}

std::span<const u32> GameShaders::Find(u64 hash) const {
    const auto it = shaders.find(hash);
    return it != shaders.end() ? std::span<const u32>{it->second} : std::span<const u32>{};
}

} // namespace Port
