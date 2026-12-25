// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <sstream>

#include "port/button_sheet.h"

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>
#ifdef __clang__
#pragma clang diagnostic pop
#endif

namespace Port {

namespace {

struct Point {
    float x;
    float y;
};

struct Rect {
    float x;
    float y;
    float w;
    float h;

    Point Center() const {
        return {x + w / 2, y + h / 2};
    }
    Rect Shrunk(float by) const {
        return {x + by, y + by, w - by * 2, h - by * 2};
    }
};

struct Color {
    float r;
    float g;
    float b;
};

constexpr Color White{1, 1, 1};
constexpr Color Black{0, 0, 0};
constexpr Color Grey{0.5f, 0.5f, 0.5f};

// Distances to the edge of a shape, below zero inside it.

float ToBox(Point p, Rect box, float corner) {
    const Point center = box.Center();
    const float x = std::abs(p.x - center.x) - box.w / 2 + corner;
    const float y = std::abs(p.y - center.y) - box.h / 2 + corner;
    return std::hypot(std::max(x, 0.0f), std::max(y, 0.0f)) + std::min(std::max(x, y), 0.0f) -
           corner;
}

float ToCircle(Point p, Point center, float radius) {
    return std::hypot(p.x - center.x, p.y - center.y) - radius;
}

float ToLine(Point p, Point a, Point b, float thickness) {
    const Point along{b.x - a.x, b.y - a.y};
    const Point from{p.x - a.x, p.y - a.y};
    const float t = std::clamp((from.x * along.x + from.y * along.y) /
                                   (along.x * along.x + along.y * along.y),
                               0.0f, 1.0f);
    return std::hypot(from.x - along.x * t, from.y - along.y * t) - thickness / 2;
}

float ToPolygon(Point p, std::span<const Point> corners) {
    float distance = 1e9f;
    bool inside = false;
    for (std::size_t i = 0, j = corners.size() - 1; i < corners.size(); j = i++) {
        distance = std::min(distance, ToLine(p, corners[j], corners[i], 0));
        if ((corners[i].y > p.y) != (corners[j].y > p.y) &&
            p.x < (corners[j].x - corners[i].x) * (p.y - corners[i].y) /
                          (corners[j].y - corners[i].y) +
                      corners[i].x) {
            inside = !inside;
        }
    }
    return inside ? -distance : distance;
}

/// A box with the lower corners much rounder than the upper ones, like the shoulder buttons.
float ToShoulder(Point p, Rect box, float small, float large, bool round_top) {
    const bool top = p.y < box.Center().y;
    return ToBox(p, box, top == round_top ? large : small);
}

class Canvas {
public:
    explicit Canvas(int scale_) : scale{scale_}, pixels(ButtonSheet::Width * scale * Height()) {}

    /// Draws a shape, given by the distance to its edge, over what is there.
    template <typename Distance>
    void Fill(Rect area, Color color, Distance&& distance, float opacity = 1) {
        ForEach(area, [&](Point p, Pixel& pixel) {
            Blend(pixel, color,
                  opacity * std::clamp(0.5f - distance(p) * static_cast<float>(scale), 0.0f, 1.0f));
        });
    }

    /// The soft dark edge that keeps the buttons readable on a bright picture.
    template <typename Distance>
    void Shadow(Rect area, Distance&& distance) {
        ForEach(area, [&](Point p, Pixel& pixel) {
            const float d = std::max(distance(p), 0.0f) / 2.6f;
            Blend(pixel, Black, 0.42f * std::max(0.0f, 1 - d) * std::max(0.0f, 1 - d));
        });
    }

    void Clear(Rect area) {
        ForEach(area, [](Point, Pixel& pixel) { pixel = {}; });
    }

    /// Takes over the game's own picture.
    void Copy(std::span<const std::uint8_t> original) {
        ForEach({0, 0, ButtonSheet::Width, ButtonSheet::Height}, [&](Point p, Pixel& pixel) {
            const float x = p.x - 0.5f, y = p.y - 0.5f;
            const int left = static_cast<int>(std::floor(x)), top = static_cast<int>(std::floor(y));
            Pixel sum{};
            for (int i = 0; i < 4; ++i) {
                const int px = std::clamp(left + i % 2, 0, ButtonSheet::Width - 1);
                const int py = std::clamp(top + i / 2, 0, ButtonSheet::Height - 1);
                const float part = (i % 2 ? x - left : left + 1 - x) *
                                   (i / 2 ? y - top : top + 1 - y) / 255.0f;
                const auto* from = &original[(py * ButtonSheet::Width + px) * 4];
                sum.b += from[0] * part;
                sum.g += from[1] * part;
                sum.r += from[2] * part;
                sum.a += from[3] * part;
            }
            pixel = sum;
        });
    }

    std::vector<std::uint8_t> Bytes() const {
        std::vector<std::uint8_t> bytes;
        bytes.reserve(pixels.size() * 4);
        for (const auto& pixel : pixels) {
            for (const float value : {pixel.b, pixel.g, pixel.r, pixel.a}) {
                bytes.push_back(static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255 + 0.5f));
            }
        }
        return bytes;
    }

    int Scale() const {
        return scale;
    }

private:
    struct Pixel {
        float r, g, b, a;
    };

    int Height() const {
        return ButtonSheet::Height * scale;
    }

    template <typename Visit>
    void ForEach(Rect area, Visit&& visit) {
        const int width = ButtonSheet::Width * scale;
        const int left = std::max(0, static_cast<int>(std::floor(area.x * scale)));
        const int top = std::max(0, static_cast<int>(std::floor(area.y * scale)));
        const int right = std::min(width, static_cast<int>(std::ceil((area.x + area.w) * scale)));
        const int bottom = std::min(Height(), static_cast<int>(std::ceil((area.y + area.h) * scale)));
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                visit(Point{(x + 0.5f) / scale, (y + 0.5f) / scale}, pixels[y * width + x]);
            }
        }
    }

    static void Blend(Pixel& under, Color color, float a) {
        if (a <= 0) {
            return;
        }
        const float total = a + under.a * (1 - a);
        const auto mix = [&](float over, float below) {
            return (over * a + below * under.a * (1 - a)) / total;
        };
        under = {mix(color.r, under.r), mix(color.g, under.g), mix(color.b, under.b), total};
    }

    int scale;
    std::vector<Pixel> pixels;
};

/// Draws text a little bolder than the font, to match the lettering of the game.
class Lettering {
public:
    Lettering(Canvas& canvas_, std::span<const std::uint8_t> file) : canvas{canvas_} {
        works = !file.empty() &&
                stbtt_InitFont(&font, file.data(), stbtt_GetFontOffsetForIndex(file.data(), 0));
        if (works) {
            int x0, y0, x1;
            stbtt_GetCodepointBox(&font, 'H', &x0, &y0, &x1, &capital);
        }
    }

    float Width(const std::string& text, float height) const {
        if (!works) {
            return 0;
        }
        int sum = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            int advance, bearing;
            stbtt_GetCodepointHMetrics(&font, static_cast<unsigned char>(text[i]), &advance,
                                       &bearing);
            sum += advance;
            if (i + 1 < text.size()) {
                sum += stbtt_GetCodepointKernAdvance(&font, text[i], text[i + 1]);
            }
        }
        return static_cast<float>(sum) * height / static_cast<float>(capital);
    }

    /// Centers the text in the box, with capitals of this height or less if it doesn't fit.
    void Draw(const std::string& text, Rect box, float height, Color color, bool shadow = false) {
        const float width = Width(text, height);
        if (width <= 0) {
            return;
        }
        if (width > box.w) {
            height *= box.w / width;
        }
        const Point center = box.Center();
        const float size = height / static_cast<float>(capital); // Sheet pixels per font unit.
        const float baseline = center.y + height / 2;
        float x = center.x - Width(text, height) / 2;
        if (shadow) {
            Glyphs(text, x, baseline, size, Black, true);
        }
        Glyphs(text, x, baseline, size, color, false);
    }

private:
    void Glyphs(const std::string& text, float x, float baseline, float size, Color color,
                bool shadow) {
        const float pixels = size * static_cast<float>(canvas.Scale());
        constexpr float Bold = 0.045f; ///< Part of the height of a capital.
        const float weight = Bold * static_cast<float>(capital) * size;
        constexpr int Padding = 12;
        constexpr float PerPixel = 10; ///< Steps of the distance for a pixel.
        for (std::size_t i = 0; i < text.size(); ++i) {
            const int character = static_cast<unsigned char>(text[i]);
            int width, height, left, top;
            unsigned char* field = stbtt_GetCodepointSDF(&font, pixels, character, Padding, 128,
                                                         PerPixel, &width, &height, &left, &top);
            if (field) {
                const float s = static_cast<float>(canvas.Scale());
                const Rect area{x + left / s, baseline + top / s, width / s, height / s};
                const auto distance = [&](Point p) {
                    const float fx = std::clamp((p.x - area.x) * s - 0.5f, 0.0f, width - 1.001f);
                    const float fy = std::clamp((p.y - area.y) * s - 0.5f, 0.0f, height - 1.001f);
                    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
                    const auto at = [&](int dx, int dy) {
                        return static_cast<float>(
                            field[std::min(iy + dy, height - 1) * width + std::min(ix + dx, width - 1)]);
                    };
                    const float tx = fx - ix, ty = fy - iy;
                    const float value = (at(0, 0) * (1 - tx) + at(1, 0) * tx) * (1 - ty) +
                                        (at(0, 1) * (1 - tx) + at(1, 1) * tx) * ty;
                    return (128 - value) / PerPixel / s - weight / 2;
                };
                if (shadow) {
                    canvas.Shadow(area, distance);
                } else {
                    canvas.Fill(area, color, distance);
                }
                stbtt_FreeSDF(field, nullptr);
            }
            int advance, bearing;
            stbtt_GetCodepointHMetrics(&font, character, &advance, &bearing);
            if (i + 1 < text.size()) {
                advance += stbtt_GetCodepointKernAdvance(&font, character, text[i + 1]);
            }
            x += static_cast<float>(advance) * size;
        }
    }

    Canvas& canvas;
    stbtt_fontinfo font{};
    int capital = 1;
    bool works = false;
};

struct Sprite {
    PadButton button;
    Rect rect;
    enum Kind {
        Button,  ///< The button by itself.
        Text,    ///< Only its name.
        Prompt,  ///< The middle of a larger picture that asks to press it.
    } kind = Button;
};

/// Where the buttons are in the game's sheet. The d-pad pictures that show several directions stay,
/// because arrows say the same about keys.
constexpr std::array Sprites{
    Sprite{PadButton::Cross, {295, 261, 30, 30}},
    Sprite{PadButton::Cross, {107, 149, 54, 54}},
    Sprite{PadButton::Circle, {295, 325, 30, 30}},
    Sprite{PadButton::Circle, {107, 205, 54, 54}},
    Sprite{PadButton::Circle, {252, 20, 26, 26}, Sprite::Prompt},
    Sprite{PadButton::Circle, {40, 122, 26, 26}, Sprite::Prompt},
    Sprite{PadButton::Square, {295, 293, 30, 30}},
    Sprite{PadButton::Square, {107, 317, 54, 54}},
    Sprite{PadButton::Triangle, {263, 229, 30, 30}},
    Sprite{PadButton::Triangle, {107, 261, 54, 54}},
    Sprite{PadButton::L1, {217, 349, 42, 26}},
    Sprite{PadButton::L1, {185, 103, 76, 44}},
    Sprite{PadButton::L1, {79, 285, 25, 22}, Sprite::Text},
    Sprite{PadButton::R1, {217, 293, 42, 26}},
    Sprite{PadButton::R1, {1, 331, 76, 44}},
    Sprite{PadButton::R1, {379, 175, 27, 22}, Sprite::Text},
    Sprite{PadButton::L2, {217, 321, 42, 26}},
    Sprite{PadButton::L2, {107, 103, 76, 44}},
    Sprite{PadButton::R2, {217, 265, 42, 26}},
    Sprite{PadButton::R2, {1, 285, 76, 44}},
    Sprite{PadButton::L3, {217, 237, 43, 26}},
    Sprite{PadButton::L3, {329, 47, 77, 44}},
    Sprite{PadButton::R3, {261, 67, 46, 26}},
    Sprite{PadButton::R3, {329, 1, 84, 44}},
    Sprite{PadButton::LeftStick, {379, 149, 35, 24}},
    Sprite{PadButton::LeftStick, {333, 103, 61, 40}},
    Sprite{PadButton::RightStick, {263, 203, 38, 24}},
    Sprite{PadButton::RightStick, {263, 103, 68, 40}},
    Sprite{PadButton::Up, {263, 325, 30, 30}},
    Sprite{PadButton::Up, {271, 149, 52, 52}},
    Sprite{PadButton::Down, {263, 293, 30, 30}},
    Sprite{PadButton::Down, {217, 149, 52, 52}},
    Sprite{PadButton::Left, {263, 261, 30, 30}},
    Sprite{PadButton::Left, {163, 311, 52, 52}},
    Sprite{PadButton::Right, {359, 229, 30, 30}},
    Sprite{PadButton::Right, {163, 257, 52, 52}},
    Sprite{PadButton::Touchpad, {217, 203, 44, 32}},
    Sprite{PadButton::Touchpad, {1, 227, 80, 56}},
    Sprite{PadButton::Options, {203, 67, 56, 32}},
    Sprite{PadButton::Options, {1, 169, 101, 56}},
};

class Drawing {
public:
    Drawing(const ButtonSheet& sheet_, int scale)
        : sheet{sheet_}, canvas{scale}, letters{canvas, sheet.font} {
        canvas.Copy(sheet.original);
    }

    std::vector<std::uint8_t> Run() {
        for (const auto& sprite : Sprites) {
            if (sheet.style == ButtonSheet::Style::Xbox) {
                DrawXbox(sprite);
            } else {
                DrawKey(sprite);
            }
        }
        return canvas.Bytes();
    }

private:
    /// The white outline around black that every button in the game has.
    template <typename Distance>
    void Outlined(Rect area, float line, Distance&& distance) {
        canvas.Shadow(area, distance);
        canvas.Fill(area, White, distance);
        canvas.Fill(area, Black, [&](Point p) { return distance(p) + line; });
    }

    void DrawXbox(const Sprite& sprite) {
        const Rect rect = sprite.rect;
        const Point center = rect.Center();
        const float size = rect.h / 30; // Small sprites are 30 high, large ones 54.
        switch (sprite.button) {
        case PadButton::Cross:
            return RoundButton(sprite, "A", {0.55f, 0.90f, 0.35f});
        case PadButton::Circle:
            return RoundButton(sprite, "B", {1.0f, 0.42f, 0.36f});
        case PadButton::Square:
            return RoundButton(sprite, "X", {0.40f, 0.70f, 1.0f});
        case PadButton::Triangle:
            return RoundButton(sprite, "Y", {1.0f, 0.80f, 0.25f});
        case PadButton::L1:
            return Shoulder(sprite, "LB", false);
        case PadButton::R1:
            return Shoulder(sprite, "RB", false);
        case PadButton::L2:
            return Shoulder(sprite, "LT", true);
        case PadButton::R2:
            return Shoulder(sprite, "RT", true);
        case PadButton::L3: {
            const Rect name{rect.x, rect.y, rect.w * 0.40f, rect.h};
            canvas.Clear(name);
            return letters.Draw("LS", {name.x + 1, name.y + rect.h * 0.12f, name.w - 2, name.h},
                                rect.h * 0.40f, White, true);
        }
        case PadButton::R3: {
            const float left = rect.w * 0.575f;
            const Rect name{rect.x + left, rect.y, rect.w - left, rect.h};
            canvas.Clear(name);
            return letters.Draw("RS", {name.x + 1, name.y + rect.h * 0.12f, name.w - 2, name.h},
                                rect.h * 0.40f, White, true);
        }
        case PadButton::Touchpad: // The View button: two windows.
        case PadButton::Options: { // The Menu button: three lines.
            canvas.Clear(rect);
            const float radius = rect.h * 0.40f;
            Outlined(rect, 1.6f * size * 0.8f, [&](Point p) { return ToCircle(p, center, radius); });
            const float r = radius * 0.48f;
            if (sprite.button == PadButton::Options) {
                for (const float y : {-0.75f, 0.0f, 0.75f}) {
                    canvas.Fill(rect, White, [&](Point p) {
                        return ToLine(p, {center.x - r, center.y + y * r},
                                      {center.x + r, center.y + y * r}, radius * 0.16f);
                    });
                }
                return;
            }
            const Rect back{center.x - r * 1.1f, center.y - r * 0.95f, r * 1.4f, r * 1.2f};
            const Rect front{center.x - r * 0.35f, center.y - r * 0.25f, r * 1.4f, r * 1.2f};
            const float line = radius * 0.13f;
            for (const Rect& window : {back, front}) {
                canvas.Fill(rect, White, [&](Point p) { return ToBox(p, window, line); });
                canvas.Fill(rect, Black,
                            [&](Point p) { return ToBox(p, window.Shrunk(line), 0); });
            }
            return;
        }
        default:
            return; // Sticks and the d-pad look the same.
        }
    }

    void RoundButton(const Sprite& sprite, const char* name, Color color) {
        const Rect rect = sprite.rect;
        const Point center = rect.Center();
        float radius = rect.w * (rect.w > 40 ? 0.43f : 0.385f);
        if (sprite.kind == Sprite::Prompt) {
            radius = rect.w * 0.47f;
        } else {
            canvas.Clear(rect);
        }
        Outlined(rect, radius * 0.11f, [&](Point p) { return ToCircle(p, center, radius); });
        letters.Draw(name, rect, radius * 1.02f, color);
    }

    void Shoulder(const Sprite& sprite, const char* name, bool round_top) {
        const Rect rect = sprite.rect;
        canvas.Clear(rect);
        if (sprite.kind == Sprite::Text) {
            return letters.Draw(name, rect.Shrunk(2), rect.h * 0.62f, White, true);
        }
        const float edge = rect.h * 0.105f;
        const Rect box = rect.Shrunk(edge);
        Outlined(rect, rect.h * 0.05f, [&](Point p) {
            return ToShoulder(p, box, rect.h * 0.11f, rect.h * 0.40f, round_top);
        });
        letters.Draw(name, box.Shrunk(edge), rect.h * 0.42f, White);
    }

    void DrawKey(const Sprite& sprite) {
        std::string name = sheet.key_of(sprite.button);
        Rect rect = sprite.rect;
        if (sprite.kind == Sprite::Prompt) {
            const Point center = rect.Center();
            Outlined(rect, 1.3f,
                     [&](Point p) { return ToCircle(p, center, sprite.rect.w * 0.47f); });
            rect = rect.Shrunk(3.5f);
        } else {
            canvas.Clear(rect);
        }
        if (sprite.button == PadButton::RightStick) {
            return Mouse(rect, "move");
        }
        if (sprite.button == PadButton::LeftStick) {
            return FourKeys(rect, name);
        }
        if (sprite.kind == Sprite::Text) {
            if (IsMouse(name)) {
                return Mouse(rect, name);
            }
            return letters.Draw(KeyLabel(name), rect.Shrunk(2), rect.h * 0.62f, White, true);
        }
        if (IsMouse(name)) {
            return Mouse(rect, name);
        }
        Key(rect, name, 0.10f);
    }

    static bool IsMouse(const std::string& name) {
        return name.find("button") != name.npos || name.starts_with("mousewheel");
    }

    void Key(Rect rect, const std::string& name, float margin) {
        const float size = std::min(rect.h, 54.0f);
        const float edge = size * margin;
        const std::string label = KeyLabel(name);
        const bool has_symbol = name == "space" || name == "enter" || name == "backspace" ||
                                name == "up" || name == "down" || name == "left" || name == "right";
        const float height = size * 0.40f;
        Rect box = rect.Shrunk(edge);
        // As wide as the text needs, but at least square.
        const float wanted =
            has_symbol ? (name == "space" ? box.h * 1.25f : box.h)
                       : std::max(box.h, letters.Width(label, height) + size * 0.42f);
        const float width = std::min(box.w, wanted);
        box = {rect.Center().x - width / 2, box.y, width, box.h};
        Outlined(rect, size * 0.045f, [&](Point p) { return ToBox(p, box, size * 0.15f); });
        // The front of the key below its top.
        const float lip = size * 0.10f;
        canvas.Fill(rect, Grey, [&](Point p) {
            return std::max(ToBox(p, box.Shrunk(size * 0.045f), size * 0.10f),
                            box.y + box.h - size * 0.045f - lip * 0.75f - p.y);
        });
        const Rect top{box.x, box.y, box.w, box.h - lip};
        if (has_symbol) {
            return Symbol(top, name);
        }
        letters.Draw(label, {top.x + size * 0.11f, top.y, top.w - size * 0.22f, top.h}, height,
                     White);
    }

    void Symbol(Rect area, const std::string& name) {
        const Point c = area.Center();
        const float r = std::min(area.h, area.w) * 0.24f;
        const float line = r * 0.36f;
        const auto stroke = [&](Point a, Point b) {
            canvas.Fill(area, White, [&](Point p) { return ToLine(p, a, b, line); });
        };
        if (name == "space") {
            const float w = area.w * 0.29f;
            stroke({c.x - w, c.y}, {c.x - w, c.y + r * 0.75f});
            stroke({c.x - w, c.y + r * 0.75f}, {c.x + w, c.y + r * 0.75f});
            stroke({c.x + w, c.y + r * 0.75f}, {c.x + w, c.y});
        } else if (name == "enter") {
            stroke({c.x + r, c.y - r}, {c.x + r, c.y + r * 0.35f});
            stroke({c.x + r, c.y + r * 0.35f}, {c.x - r, c.y + r * 0.35f});
            stroke({c.x - r, c.y + r * 0.35f}, {c.x - r * 0.35f, c.y - r * 0.3f});
            stroke({c.x - r, c.y + r * 0.35f}, {c.x - r * 0.35f, c.y + r});
        } else if (name == "backspace") {
            stroke({c.x + r * 1.2f, c.y}, {c.x - r * 1.2f, c.y});
            stroke({c.x - r * 1.2f, c.y}, {c.x - r * 0.45f, c.y - r * 0.7f});
            stroke({c.x - r * 1.2f, c.y}, {c.x - r * 0.45f, c.y + r * 0.7f});
        } else {
            Arrow(area, c, r * 1.15f, name);
        }
    }

    void Arrow(Rect area, Point c, float r, const std::string& way, Color color = White) {
        const Point ahead = way == "up"     ? Point{0, -1}
                            : way == "down" ? Point{0, 1}
                            : way == "left" ? Point{-1, 0}
                                            : Point{1, 0};
        const Point side{-ahead.y, ahead.x};
        const auto at = [&](float along, float across) {
            return Point{c.x + (ahead.x * along + side.x * across) * r,
                         c.y + (ahead.y * along + side.y * across) * r};
        };
        const std::array corners{at(0.75f, 0), at(-0.55f, 0.85f), at(-0.55f, -0.85f)};
        canvas.Fill(area, color, [&](Point p) { return ToPolygon(p, corners); });
    }

    /// The four keys to walk with: their letters on one key, or arrows.
    void FourKeys(Rect rect, const std::string& names) {
        std::istringstream stream{names};
        std::string letters_together;
        bool all_short = true;
        for (std::string name; stream >> name;) {
            const std::string label = KeyLabel(name);
            all_short &= label.size() == 1;
            letters_together += label;
        }
        const float line = rect.h * 0.05f;
        const Rect box{rect.x + 1, rect.y + rect.h * 0.10f, rect.w - 2, rect.h * 0.80f};
        Outlined(rect, line, [&](Point p) { return ToBox(p, box, rect.h * 0.15f); });
        if (all_short && letters_together.size() == 4) {
            return letters.Draw(letters_together, box.Shrunk(rect.h * 0.075f), rect.h * 0.36f, White);
        }
        const Point c = box.Center();
        const float r = box.h * 0.17f;
        const float away = box.h * 0.28f;
        Arrow(rect, {c.x, c.y - away}, r, "up");
        Arrow(rect, {c.x, c.y + away}, r, "down");
        Arrow(rect, {c.x - away * 1.3f, c.y}, r, "left");
        Arrow(rect, {c.x + away * 1.3f, c.y}, r, "right");
    }

    /// A mouse with the button to press in colour.
    void Mouse(Rect rect, const std::string& what) {
        const Point c = rect.Center();
        const float height = rect.h * 0.80f;
        const float width = height * 0.68f;
        const Rect body{c.x - width / 2, c.y - height / 2, width, height};
        const float round = width * 0.48f;
        const float line = std::max(height * 0.055f, 1.0f);
        const auto to_body = [&](Point p) { return ToBox(p, body, round); };
        Outlined(rect, line, to_body);
        const float split = body.y + height * 0.45f; ///< Where the buttons end.
        const auto inside = [&](Point p) { return to_body(p) + line * 1.7f; };
        constexpr Color Pressed{0.45f, 0.80f, 1.0f};
        if (what == "leftbutton" || what == "rightbutton") {
            const float sign = what == "leftbutton" ? 1.0f : -1.0f;
            canvas.Fill(rect, Pressed, [&](Point p) {
                return std::max({inside(p), p.y - split + line * 0.7f,
                                 (p.x - c.x) * sign + line * 0.9f});
            });
        }
        canvas.Fill(rect, White, [&](Point p) {
            return std::max(ToLine(p, {body.x, split}, {body.x + width, split}, line), to_body(p));
        });
        if (what == "leftbutton" || what == "rightbutton") {
            canvas.Fill(rect, White, [&](Point p) {
                return ToLine(p, {c.x, body.y + line}, {c.x, split}, line);
            });
        }
        const Rect wheel{c.x - width * 0.12f, body.y + height * 0.14f, width * 0.24f,
                         height * 0.24f};
        if (what == "middlebutton" || what.starts_with("mousewheel")) {
            const Rect large{c.x - width * 0.17f, body.y + height * 0.11f, width * 0.34f,
                             height * 0.29f};
            canvas.Fill(rect, Pressed, [&](Point p) { return ToBox(p, large, large.w / 2); });
        } else if (what == "move" || what.starts_with("sidebutton")) {
            canvas.Fill(rect, White, [&](Point p) { return ToBox(p, wheel, wheel.w / 2); });
        }
        const float away = width / 2 + rect.h * 0.17f;
        const float r = rect.h * 0.13f;
        if (what == "move") {
            for (const bool left : {true, false}) {
                const Point at{c.x + (left ? -away : away), c.y};
                const std::string way = left ? "left" : "right";
                canvas.Shadow(rect, [&](Point p) { return ToCircle(p, at, r * 0.6f); });
                Arrow(rect, at, r, way);
            }
        } else if (what.starts_with("sidebutton")) {
            const float y = body.y + height * (what == "sidebuttonback" ? 0.72f : 0.56f);
            canvas.Fill(rect, Pressed, [&](Point p) {
                return ToLine(p, {body.x + line, y}, {body.x + line, y + height * 0.08f}, line * 3);
            });
        } else if (what == "mousewheelup" || what == "mousewheeldown") {
            Arrow(rect, {c.x, body.y + height * 0.70f}, r, what.substr(10));
        }
    }

    const ButtonSheet& sheet;
    Canvas canvas;
    Lettering letters;
};

} // namespace

std::vector<std::uint8_t> ButtonSheet::Draw(int scale) const {
    return Drawing{*this, scale}.Run();
}

std::string KeyLabel(const std::string& name) {
    static const std::map<std::string, std::string> labels{
        {"grave", "`"},          {"tilde", "~"},           {"exclamation", "!"},
        {"at", "@"},             {"hash", "#"},            {"dollar", "$"},
        {"percent", "%"},        {"caret", "^"},           {"ampersand", "&"},
        {"asterisk", "*"},       {"lparen", "("},          {"rparen", ")"},
        {"minus", "-"},          {"underscore", "_"},      {"equals", "="},
        {"plus", "+"},           {"lbracket", "["},        {"rbracket", "]"},
        {"lbrace", "{"},         {"rbrace", "}"},          {"backslash", "\\"},
        {"pipe", "|"},           {"semicolon", ";"},       {"colon", ":"},
        {"apostrophe", "'"},     {"quote", "\""},          {"comma", ","},
        {"less", "<"},           {"period", "."},          {"greater", ">"},
        {"slash", "/"},          {"question", "?"},        {"escape", "Esc"},
        {"printscreen", "PrtSc"}, {"scrolllock", "ScrLk"}, {"pausebreak", "Pause"},
        {"delete", "Del"},       {"insert", "Ins"},        {"pgup", "PgUp"},
        {"pgdown", "PgDn"},      {"capslock", "Caps"},     {"lshift", "Shift"},
        {"rshift", "RShift"},    {"lctrl", "Ctrl"},        {"rctrl", "RCtrl"},
        {"lalt", "Alt"},         {"ralt", "RAlt"},         {"lmeta", "Win"},
        {"rmeta", "RWin"},       {"lwin", "Win"},          {"rwin", "RWin"},
        {"kpperiod", "Num ."},   {"kpcomma", "Num ,"},     {"kpslash", "Num /"},
        {"kpasterisk", "Num *"}, {"kpminus", "Num -"},     {"kpplus", "Num +"},
        {"kpequals", "Num ="},   {"kpenter", "Num Enter"}, {"leftbutton", "Left mouse button"},
        {"rightbutton", "Right mouse button"},
        {"middlebutton", "Middle mouse button"},
        {"sidebuttonback", "Mouse back"},
        {"sidebuttonforward", "Mouse forward"},
        {"mousewheelup", "Mouse wheel up"},
        {"mousewheeldown", "Mouse wheel down"},
        {"mousewheelleft", "Mouse wheel left"},
        {"mousewheelright", "Mouse wheel right"},
        {"", "-"},
    };
    if (const auto it = labels.find(name); it != labels.end()) {
        return it->second;
    }
    if (name.size() == 3 && name.starts_with("kp")) {
        return "Num " + name.substr(2);
    }
    std::string label = name;
    label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
    return label;
}

} // namespace Port
