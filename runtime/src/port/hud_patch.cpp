// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>
#include <string_view>

#include "port/hud_patch.h"

// The interface consists of Flash movies. Every movie has the size of the whole layout, with its
// contents where they belong on a 16:9 screen, and is drawn at a position that is 0, 0 for all but
// those that follow something in the scene. Moving one is a matter of adding to that position.
//
// The movies consist of rectangles, among them fades, dimmed backgrounds and pictures that cover
// the whole layout. Those are enlarged to cover the whole output.

namespace Port {

namespace {

constexpr u32 CaveStart = 0x2fc9a80; // Behind what ScaleInterface puts there.

// Two functions draw a movie: rdi is the movie, xmm0 and xmm1 the position.
constexpr std::array<u32, 2> DrawMovie{0x5ec830, 0x5ed300};
constexpr std::array<u8, 13> DrawMovieStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41,
                                            0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
// A third one has the same code inside: rbx is the movie, and this stores the position.
//   vmovaps [rbp-60h], xmm0; vmovaps [rbp-70h], xmm1
constexpr u32 StorePosition = 0x42fde3;
constexpr std::array<u8, 10> StorePositionCode{0xc5, 0xf8, 0x29, 0x45, 0xa0,
                                               0xc5, 0xf8, 0x29, 0x4d, 0x90};

constexpr u32 MovieName = 0x480;

// Two functions draw a rectangle: rsi is its matrix and r8 its shape.
constexpr std::array<u32, 2> DrawRectangle{0x5ee530, 0x5eec00};
constexpr std::array<u8, 6> DrawRectangleStart{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57};

constexpr float LayoutWidth = 1920.0f;
constexpr float LayoutHeight = 1080.0f;

struct Anchor {
    std::string_view movie;
    float x; ///< -1 is the left edge, 1 the right one and 0 the middle.
    float y; ///< -1 is the top edge, 1 the bottom one and 0 the middle.
};

constexpr std::array Anchors{
    Anchor{"combat/swf/btl_menu_main_wep.swf", -1, 1}, // The weapons
    Anchor{"combat/swf/btl_menu_set_name.swf", -1, 1}, // Name of the weapon in use
    Anchor{"combat/swf/btl_menu_info.swf", -1, 0},
    Anchor{"coin_info/swf/coin_info.swf", 1, -1},
    Anchor{"item_info/swf/item_info_member.swf", 1, 0}, // What was found or unlocked
    Anchor{"key_help/swf/key_help.swf", 1, 0},
    Anchor{"status/swf/status_noctis.swf", 1, 1},
    Anchor{"status/swf/status_member.swf", 1, 1},
};

struct Position {
    float x;
    float y;
};

/// Menus park things that they don't need beside the layout, where a 16:9 screen ends.
constexpr std::array<std::string_view, 6> Menus{
    "common/cmn_yubi_cursor/", "help_menu/",   "main_equip/", "pause/",
    "system_window/",          "title_option/"};

/// From the edge of the layout to the edge of the output, in pixels of the layout.
Position border;

/// The hand that points at a line of a menu. A spare one blinks at 0, 0 of the layout, so that a
/// 16:9 screen shows nothing of it but the lowest row.
constexpr std::string_view Pointer = "common/cmn_yubi_cursor/";

/// True while a movie of a menu is drawn.
thread_local bool is_menu;
/// True while a pointer is drawn, and where.
thread_local bool is_pointer;
thread_local Position pointer;

Position PS4_SYSV_ABI MoveMovie(const u8* movie, float x, float y) {
    const char* text;
    std::memcpy(&text, movie + MovieName, sizeof(text));
    const std::string_view name{text ? text : ""};
    is_menu = std::ranges::any_of(Menus, [&](auto menu) { return name.starts_with(menu); });
    is_pointer = name.starts_with(Pointer);
    pointer = {x, y};
    if (GetSettings().hud_position != Settings::HudAtEdges) {
        return {0.0f, 0.0f};
    }
    const auto anchor = std::ranges::find(Anchors, name, &Anchor::movie);
    if (anchor == Anchors.end()) {
        return {0.0f, 0.0f};
    }
    return {anchor->x * border.x, anchor->y * border.y};
}

struct Matrix {
    float scale_x;
    float scale_y;
    float skew_x;
    float skew_y;
    float x;
    float y;
};

/// What the layout needs in one direction.
struct Extent {
    Extent(float from, float to, float scale, float shift, float layout, float parent) {
        const auto [low, high] = std::minmax({from * scale + shift, to * scale + shift});
        constexpr float tolerance = 12.0f; // Some covers miss the edges by a few pixels.
        covers = low <= tolerance && high >= layout - tolerance;
        is_outside = high <= 0.0f || low >= layout;
        const float middle = parent + (low + high) / 2;
        is_middle_outside = middle <= 0.0f || middle >= layout;
    }
    bool covers;
    bool is_outside;
    bool is_middle_outside;
};

void PS4_SYSV_ABI PlaceRectangle(const Matrix* from, const u8* shape, Matrix* to) {
    *to = *from;
    const u8* corners;
    if (!shape || (std::memcpy(&corners, shape + 8, sizeof(corners)), !corners)) {
        return;
    }
    std::array<float, 4> bounds; // Left, top, right and bottom are in front of the corners.
    std::memcpy(&bounds, corners - sizeof(bounds), sizeof(bounds));
    if (from->skew_x != 0.0f || from->skew_y != 0.0f) {
        return;
    }
    const Extent x{bounds[0], bounds[2], from->scale_x, from->x, LayoutWidth, pointer.x};
    const Extent y{bounds[1], bounds[3], from->scale_y, from->y, LayoutHeight, pointer.y};
    if ((is_menu && !is_pointer && (x.is_outside || y.is_outside)) ||
        (is_pointer && (x.is_middle_outside || y.is_middle_outside))) {
        to->scale_x = to->scale_y = 0.0f;
        return;
    }
    float stretch_x = x.covers ? 1.0f + 2.0f * border.x / LayoutWidth : 1.0f;
    float stretch_y = y.covers ? 1.0f + 2.0f * border.y / LayoutHeight : 1.0f;
    if (x.covers && y.covers) {
        stretch_x = stretch_y = std::max(stretch_x, stretch_y); // Keeps the shape of a picture.
    }
    to->scale_x *= stretch_x;
    to->scale_y *= stretch_y;
    to->x = (to->x - LayoutWidth / 2) * stretch_x + LayoutWidth / 2;
    to->y = (to->y - LayoutHeight / 2) * stretch_y + LayoutHeight / 2;
}

} // namespace

bool IsKnownHud(const Patcher& patcher) {
    return std::ranges::all_of(
               DrawMovie,
               [&](u32 function) { return patcher.HoldsValue(function, DrawMovieStart); }) &&
           std::ranges::all_of(
               DrawRectangle,
               [&](u32 function) { return patcher.HoldsValue(function, DrawRectangleStart); }) &&
           patcher.HoldsValue(StorePosition, StorePositionCode) &&
           patcher.HoldsValue(CaveStart, std::array<u8, 512>{});
}

void MoveHud(const Patcher& patcher, Settings::Size output) {
    border = {std::max(0.0f, (LayoutHeight * output.Aspect() - LayoutWidth) / 2),
              std::max(0.0f, (LayoutWidth / output.Aspect() - LayoutHeight) / 2)};

    u32 cave = CaveStart;
    const auto put = [&](const auto& code) {
        patcher.Write(cave, code);
        cave += static_cast<u32>(sizeof(code));
    };
    const auto call = [&](auto* function) {
        put(std::array<u8, 2>{0x48, 0xb8}); // mov rax, function
        put(function);
        put(std::array<u8, 2>{0xff, 0xd0}); // call rax
    };
    const auto jump = [&](u32 target) {
        put(u8{0xe9});
        put(target - (cave + 4));
    };
    for (const u32 function : DrawMovie) {
        cave = (cave + 15) & ~15u;
        patcher.Write(function, u8{0xe9}); // jmp cave
        patcher.Write(function + 1, cave - (function + 5));
        put(std::array<u8, 5>{0x57, 0x48, 0x83, 0xec, 0x20});       // push rdi; sub rsp, 20h
        put(std::array<u8, 5>{0xc5, 0xf8, 0x11, 0x04, 0x24});       // vmovups [rsp], xmm0
        put(std::array<u8, 6>{0xc5, 0xf8, 0x11, 0x4c, 0x24, 0x10}); // vmovups [rsp+10h], xmm1
        call(&MoveMovie);
        put(std::array<u8, 4>{0xc5, 0xfa, 0x16, 0xc8});             // vmovshdup xmm1, xmm0
        put(std::array<u8, 5>{0xc5, 0xfa, 0x58, 0x04, 0x24});       // vaddss xmm0, xmm0, [rsp]
        put(std::array<u8, 6>{0xc5, 0xf2, 0x58, 0x4c, 0x24, 0x10}); // vaddss xmm1, xmm1, [rsp+10h]
        put(std::array<u8, 5>{0x48, 0x83, 0xc4, 0x20, 0x5f});       // add rsp, 20h; pop rdi
        put(DrawMovieStart);
        jump(function + static_cast<u32>(DrawMovieStart.size()));
    }
    for (const u32 function : DrawRectangle) {
        cave = (cave + 15) & ~15u;
        patcher.Write(function, u8{0xe9}); // jmp cave
        patcher.Write(function + 1, cave - (function + 5));
        put(std::array<u8, 3>{0x57, 0x52, 0x51});       // push rdi; push rdx; push rcx
        put(std::array<u8, 2>{0x41, 0x50});             // push r8
        put(std::array<u8, 4>{0x48, 0x83, 0xec, 0x28}); // sub rsp, 28h
        put(std::array<u8, 3>{0x48, 0x89, 0xf7});       // mov rdi, rsi
        put(std::array<u8, 3>{0x4c, 0x89, 0xc6});       // mov rsi, r8
        put(std::array<u8, 3>{0x48, 0x89, 0xe2});       // mov rdx, rsp
        call(&PlaceRectangle);
        put(std::array<u8, 5>{0x4c, 0x8b, 0x44, 0x24, 0x28}); // mov r8, [rsp+28h]
        put(std::array<u8, 5>{0x48, 0x8b, 0x4c, 0x24, 0x30}); // mov rcx, [rsp+30h]
        put(std::array<u8, 5>{0x48, 0x8b, 0x54, 0x24, 0x38}); // mov rdx, [rsp+38h]
        put(std::array<u8, 5>{0x48, 0x8b, 0x7c, 0x24, 0x40}); // mov rdi, [rsp+40h]
        put(std::array<u8, 3>{0x48, 0x89, 0xe6});             // mov rsi, rsp
        put(std::array<u8, 5>{0xe8, 0x05, 0x00, 0x00, 0x00}); // call the function, which is below
        put(std::array<u8, 5>{0x48, 0x83, 0xc4, 0x48, 0xc3}); // add rsp, 48h; ret
        put(DrawRectangleStart);
        jump(function + static_cast<u32>(DrawRectangleStart.size()));
    }

    cave = (cave + 15) & ~15u;
    patcher.Write(StorePosition, u8{0xe8}); // call cave
    patcher.Write(StorePosition + 1, cave - (StorePosition + 5));
    patcher.Write(StorePosition + 5, std::array<u8, 5>{0x0f, 0x1f, 0x44, 0x00, 0x00}); // nop
    put(StorePositionCode);
    put(std::array<u8, 7>{0x48, 0x89, 0xdf, 0x48, 0x83, 0xec, 0x08}); // mov rdi, rbx; sub rsp, 8
    call(&MoveMovie);
    put(std::array<u8, 4>{0x48, 0x83, 0xc4, 0x08});       // add rsp, 8
    put(std::array<u8, 4>{0xc5, 0xfa, 0x16, 0xc8});       // vmovshdup xmm1, xmm0
    put(std::array<u8, 5>{0xc5, 0xfa, 0x58, 0x45, 0xa0}); // vaddss xmm0, xmm0, [rbp-60h]
    put(std::array<u8, 5>{0xc5, 0xfa, 0x11, 0x45, 0xa0}); // vmovss [rbp-60h], xmm0
    put(std::array<u8, 5>{0xc5, 0xf2, 0x58, 0x4d, 0x90}); // vaddss xmm1, xmm1, [rbp-70h]
    put(std::array<u8, 5>{0xc5, 0xfa, 0x11, 0x4d, 0x90}); // vmovss [rbp-70h], xmm1
    put(u8{0xc3});                                        // ret
}

} // namespace Port
