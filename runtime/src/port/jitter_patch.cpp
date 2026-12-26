// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

#include "port/jitter_patch.h"

namespace Port {

namespace {

// The game moves the scene by a part of a pixel in each frame, and its antialiasing puts the frames
// together. It has a table of 8 places for that, points 1 to 8 of the Halton sequence. That is
// enough when the picture has as many pixels as the scene. An upscaler makes more of them, and with
// 8 places some never have a sample close to them. In noisy light they show as a grid of dots.
//
// Three functions read the table, each with the number of the frame modulo 8. They get a larger one
// that lies behind the last variable of the game, where its memory page has room left.
//
//   2279b96  lea rcx, [table]       22851a2  lea rcx, [table]       22faf79  lea rsi, [table]
//   2279b9d  and eax, 7             22851a9  mov eax, r13d          22faf80  mov ecx, edx
//                                   22851ac  add r13d, 7            22faf82  and ecx, 7
//                                   22851b0  and eax, 7
//                                   22851b3  and r13d, 7            the frame before
constexpr std::size_t NumPlaces = 128; // The largest power of two that fits into the instructions.
constexpr std::size_t GamePlaces = 8;

using Place = std::array<float, 2>;
using Table = std::array<Place, NumPlaces>;

constexpr u32 LargeTable = 0x3acb400;
static_assert(LargeTable + sizeof(Table) <= 0x3acc000); // The end of the page.

struct Reader {
    u32 address; ///< Of the `lea`.
    std::array<u8, 7> original;
};

constexpr std::array Readers{
    Reader{0x2279b96, {0x48, 0x8d, 0x0d, 0xe3, 0xb9, 0x9b, 0x00}},
    Reader{0x22851a2, {0x48, 0x8d, 0x0d, 0xd7, 0x03, 0x9b, 0x00}},
    Reader{0x22faf79, {0x48, 0x8d, 0x35, 0x00, 0xa6, 0x93, 0x00}},
};

struct Mask {
    u32 address;
    std::array<u8, 3> code; ///< In front of the 7.
    u32 length;
};

constexpr std::array Masks{
    Mask{0x2279b9d, {0x83, 0xe0}, 2}, Mask{0x22851ac, {0x41, 0x83, 0xc5}, 3},
    Mask{0x22851b0, {0x83, 0xe0}, 2}, Mask{0x22851b3, {0x41, 0x83, 0xe5}, 3},
    Mask{0x22faf82, {0x83, 0xe1}, 2},
};

Table* table{};
std::size_t num_places{};

float Halton(std::size_t index, std::size_t base) {
    float part = 1.0f;
    float result = 0.0f;
    for (; index; index /= base) {
        part /= static_cast<float>(base);
        result += part * static_cast<float>(index % base);
    }
    return result;
}

void Fill(std::size_t count) {
    num_places = count;
    for (std::size_t i = 0; i < NumPlaces; ++i) {
        const std::size_t index = i % count + 1;
        (*table)[i] = {Halton(index, 2) - 0.5f, Halton(index, 3) - 0.5f};
    }
}

} // namespace

bool IsKnownJitter(const Patcher& patcher) {
    return std::ranges::all_of(Readers,
                               [&](const Reader& reader) {
                                   return patcher.Holds(reader.address, reader.original);
                               }) &&
           std::ranges::all_of(Masks, [&](const Mask& mask) {
               return patcher.Holds(mask.address, std::span{mask.code}.first(mask.length)) &&
                      patcher.HoldsValue(mask.address + mask.length, u8{GamePlaces - 1});
           });
}

void ExtendJitter(const Patcher& patcher) {
    table = reinterpret_cast<Table*>(patcher.Address(LargeTable));
    Fill(GamePlaces);
    for (const Reader& reader : Readers) {
        const u32 next = reader.address + static_cast<u32>(reader.original.size());
        patcher.Write(reader.address + 3, LargeTable - next);
    }
    for (const Mask& mask : Masks) {
        patcher.Write(mask.address + mask.length, u8{NumPlaces - 1});
    }
}

void SetJitterFor(float ratio) {
    if (!table) {
        return; // Another version of the game.
    }
    // As many samples for each pixel of the large picture as the game has for its own.
    const float wanted = GamePlaces * std::max(ratio * ratio, 1.0f);
    const std::size_t count =
        std::bit_ceil(static_cast<std::size_t>(std::ceil(std::min<float>(wanted, NumPlaces))));
    if (count != num_places) {
        Fill(count); // A frame that is being made may get a place of either table. Both are right.
    }
}

} // namespace Port
