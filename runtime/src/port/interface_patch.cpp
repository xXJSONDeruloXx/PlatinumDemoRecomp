// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "port/interface_patch.h"

// The interface is laid out in pixels of a 1920x1080 screen, and one of those is drawn as one pixel
// of the output. To make it fill other sizes, the layout becomes a part of a larger virtual screen
// that has the shape of the output: 2580x1080 for one of 21:9, with the layout in the middle.
//
// These parts of the game are changed for it. They read the size of the output from the render
// context. hud_patch.cpp has the parts that depend on what is drawn.
//
// - Four functions work out the projection for an element. They get the size of the virtual screen
//   and an offset that centres the layout.
// - Thirteen places turn a point of the 3D scene into a position for an element. They get the size
//   of the layout, and the point is scaled so that it lands on the same spot in the virtual screen.
//
// What does not fit in place of the old code is put into the unused space behind the executable
// segment.

namespace Port {

namespace {

constexpr u32 LayoutWidth = 1920;
constexpr u32 LayoutHeight = 1080;

constexpr u32 CaveStart = 0x2fc9280;

enum class Load {
    EcxEax, ///< mov ecx, [rax+128h]; mov eax, [rax+12ch]
    EaxEcx, ///< mov eax, [rcx+128h]; mov ecx, [rcx+12ch]
    EdxEcx, ///< mov edx, [rcx+128h]; mov ecx, [rcx+12ch]
    EcxEdx, ///< mov ecx, [rax+128h]; mov edx, [rax+12ch]
};

struct Projection {
    u32 load_size;
    Load load;
    u32 offsets;             ///< Where the offsets of the projection, -w/w and h/h, are computed.
    std::array<u8, 20> code; ///< What is there.
    u8 y_register;           ///< Register for the vertical offset; the horizontal one is xmm9.
};

constexpr std::array Projections{
    Projection{0x42fe32,
               Load::EcxEax,
               0x42fe60,
               {0xc5, 0xf8, 0x57, 0xc9, 0xc5, 0xea, 0x5e, 0xd2, 0xc5, 0xda,
                0x5e, 0xe3, 0xc5, 0x72, 0x5e, 0xc8, 0xc5, 0xf8, 0x57, 0xc0},
               2},
    Projection{0x5ec8b2,
               Load::EdxEcx,
               0x5ec8de,
               {0xc5, 0xf8, 0x57, 0xc9, 0xc5, 0xea, 0x5e, 0xd2, 0xc5, 0xda,
                0x5e, 0xe3, 0xc5, 0x72, 0x5e, 0xc8, 0xc5, 0xf8, 0x57, 0xc0},
               2},
    Projection{0x5ebd87,
               Load::EdxEcx,
               0x5ebda5,
               {0xc5, 0xf8, 0x57, 0xd2, 0xc5, 0xda, 0x5e, 0xe3, 0xc5, 0x6a,
                0x5e, 0xc8, 0xc5, 0xf8, 0x57, 0xc0, 0xc5, 0xf2, 0x5e, 0xd9},
               3},
};

// The fourth one interleaves the two offsets with other code:
//   5ebb50  vxorps xmm2, xmm0, xmm2; vdivss xmm10, xmm1, xmm1
//   5ebb60  vdivss xmm9, xmm2, xmm0; vxorps xmm2, xmm2, xmm2
constexpr u32 SplitProjectionLoad = 0x5ebb23;
constexpr u32 SplitOffsetY = 0x5ebb50;
constexpr u32 SplitOffsetX = 0x5ebb60;
constexpr std::array<u8, 8> SplitOffsetYCode{0xc5, 0xf8, 0x57, 0xd2, 0xc5, 0x72, 0x5e, 0xd1};
constexpr std::array<u8, 8> SplitOffsetXCode{0xc5, 0x6a, 0x5e, 0xc8, 0xc5, 0xe8, 0x57, 0xd2};

struct Marker {
    u32 load_size;
    Load load;
    u8 point; ///< Register that holds the projected point.
};

constexpr std::array Markers{
    Marker{0x42f71e, Load::EcxEax, 3},  Marker{0x42f99c, Load::EcxEax, 4},
    Marker{0x4330d3, Load::EcxEax, 3},  Marker{0x43bff1, Load::EaxEcx, 4},
    Marker{0xdce488, Load::EcxEax, 2},  Marker{0xdd0b5f, Load::EcxEax, 1},
    Marker{0xeb1534, Load::EcxEax, 3},  Marker{0xee88f0, Load::EcxEax, 5},
    Marker{0xefce3c, Load::EcxEax, 3},  Marker{0xefdc52, Load::EcxEax, 3},
    Marker{0xefdeb1, Load::EcxEax, 3},  Marker{0xefe2c3, Load::EcxEax, 3},
    Marker{0x12d1dea, Load::EcxEax, 3},
};

// An element without a point of its own goes to the middle of the screen.
constexpr u32 MiddleLoad = 0x43c04e;

std::array<u8, 12> LoadCode(Load load) {
    switch (load) {
    case Load::EcxEax:
        return {0x8b, 0x88, 0x28, 0x01, 0x00, 0x00, 0x8b, 0x80, 0x2c, 0x01, 0x00, 0x00};
    case Load::EaxEcx:
        return {0x8b, 0x81, 0x28, 0x01, 0x00, 0x00, 0x8b, 0x89, 0x2c, 0x01, 0x00, 0x00};
    case Load::EdxEcx:
        return {0x8b, 0x91, 0x28, 0x01, 0x00, 0x00, 0x8b, 0x89, 0x2c, 0x01, 0x00, 0x00};
    case Load::EcxEdx:
        return {0x8b, 0x88, 0x28, 0x01, 0x00, 0x00, 0x8b, 0x90, 0x2c, 0x01, 0x00, 0x00};
    }
    return {};
}

/// Writes machine code one instruction after the other.
class Assembler {
public:
    Assembler(const Patcher& patcher, u32 address) : patcher{patcher}, address{address} {}

    void Bytes(std::initializer_list<u8> bytes) {
        for (const u8 byte : bytes) {
            patcher.Write(address++, byte);
        }
    }

    template <typename T>
    void Value(const T& value) {
        patcher.Write(address, value);
        address += sizeof(value);
    }

    /// The distance to an address, for an instruction that ends with it.
    void Relative(u32 target) {
        Value(target - (address + 4));
    }

    void Call(u32 target) {
        Bytes({0xe8});
        Relative(target);
    }

    void Jump(u32 target) {
        Bytes({0xe9});
        Relative(target);
    }

    void Return() {
        Bytes({0xc3});
    }

    void Nops(u32 count) {
        while (count-- > 0) {
            Bytes({0x90});
        }
    }

    /// Loads the constants that the two instructions of this kind read from the render context.
    void LoadSize(Load load, u32 width, u32 height) {
        constexpr u8 mov_eax = 0xb8, mov_ecx = 0xb9, mov_edx = 0xba;
        const bool width_in_ecx = load == Load::EcxEax || load == Load::EcxEdx;
        Bytes({width_in_ecx ? mov_ecx : load == Load::EaxEcx ? mov_eax : mov_edx});
        Value(width);
        Bytes({load == Load::EcxEax ? mov_eax : load == Load::EcxEdx ? mov_edx : mov_ecx});
        Value(height);
    }

    /// vmovss xmm, [address]
    void LoadFloat(u8 xmm, u32 source) {
        Bytes({0xc5, u8(xmm < 8 ? 0xfa : 0x7a), 0x10, u8((xmm & 7) << 3 | 5)});
        Relative(source);
    }

    /// vmulps xmm, xmm, [address], for xmm0 to xmm7
    void MultiplyVector(u8 xmm, u32 source) {
        Bytes({0xc5, u8(0x80 | (~xmm & 15) << 3), 0x59, u8(xmm << 3 | 5)});
        Relative(source);
    }

    /// vxorps xmm, xmm, xmm, for xmm0 to xmm7
    void Clear(u8 xmm) {
        Bytes({0xc5, u8(0x80 | (~xmm & 15) << 3), 0x57, u8(0xc0 | xmm << 3 | xmm)});
    }

    u32 Address() const {
        return address;
    }

    void Align(u32 alignment) {
        address = (address + alignment - 1) & ~(alignment - 1);
    }

private:
    const Patcher& patcher;
    u32 address;
};

} // namespace

bool IsKnownInterface(const Patcher& patcher) {
    const auto loads = [&](const auto& site) {
        return patcher.HoldsValue(site.load_size, LoadCode(site.load));
    };
    const auto computes = [&](const Projection& site) {
        return patcher.HoldsValue(site.offsets, site.code);
    };
    return std::ranges::all_of(Projections, loads) && std::ranges::all_of(Projections, computes) &&
           std::ranges::all_of(Markers, loads) &&
           patcher.HoldsValue(SplitProjectionLoad, LoadCode(Load::EcxEdx)) &&
           patcher.HoldsValue(SplitOffsetY, SplitOffsetYCode) &&
           patcher.HoldsValue(SplitOffsetX, SplitOffsetXCode) &&
           patcher.HoldsValue(MiddleLoad, LoadCode(Load::EaxEcx)) &&
           patcher.HoldsValue(CaveStart, std::array<u8, 2048>{});
}

void ScaleInterface(const Patcher& patcher, Settings::Size output) {
    const float aspect = output.Aspect();
    const float width = std::max<float>(LayoutWidth, LayoutHeight * aspect);
    const float height = std::max<float>(LayoutHeight, LayoutWidth / aspect);
    const auto virtual_width = static_cast<u32>(std::lround(width));
    const auto virtual_height = static_cast<u32>(std::lround(height));

    Assembler cave{patcher, CaveStart};
    const u32 point_scale = cave.Address();
    cave.Value(std::array{width / LayoutWidth, height / LayoutHeight, 1.0f, 1.0f});
    const u32 offset_x = cave.Address();
    cave.Value(-static_cast<float>(LayoutWidth) / width);
    const u32 offset_y = cave.Address();
    cave.Value(static_cast<float>(LayoutHeight) / height);

    // Size loads take 12 bytes: two constants of 5 bytes, or a call.
    for (const Projection& site : Projections) {
        Assembler load{patcher, site.load_size};
        load.LoadSize(site.load, virtual_width, virtual_height);
        load.Nops(2);

        cave.Align(16);
        Assembler offsets{patcher, site.offsets};
        offsets.Bytes({0xc5, 0xda, 0x5e, 0xe3}); // vdivss xmm4, xmm4, xmm3, as before
        offsets.Call(cave.Address());
        offsets.Nops(11);
        cave.LoadFloat(9, offset_x);
        cave.LoadFloat(site.y_register, offset_y);
        cave.Clear(0);
        cave.Return();
    }

    Assembler split_load{patcher, SplitProjectionLoad};
    split_load.LoadSize(Load::EcxEdx, virtual_width, virtual_height);
    split_load.Nops(2);
    Assembler split_y{patcher, SplitOffsetY};
    split_y.LoadFloat(10, offset_y);
    cave.Align(16);
    Assembler split_x{patcher, SplitOffsetX};
    split_x.Call(cave.Address());
    split_x.Nops(3);
    cave.LoadFloat(9, offset_x);
    cave.Clear(2);
    cave.Return();

    for (const Marker& site : Markers) {
        cave.Align(16);
        Assembler load{patcher, site.load_size};
        load.Call(cave.Address());
        load.Nops(7);
        cave.MultiplyVector(site.point, point_scale);
        cave.LoadSize(site.load, LayoutWidth, LayoutHeight);
        cave.Return();
    }

    Assembler middle{patcher, MiddleLoad};
    middle.LoadSize(Load::EaxEcx, LayoutWidth, LayoutHeight);
    middle.Nops(2);
}

} // namespace Port
