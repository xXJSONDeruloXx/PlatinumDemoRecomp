// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <string_view>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "port/settings.h"

namespace Port {

namespace {

constexpr int MinHeight = 360;
constexpr int MaxHeight = 4320;

/// Calls visit(name, member) for every setting, so that loading and saving cannot drift apart.
template <typename Self, typename Visitor>
void VisitAll(Self& self, Visitor&& visit) {
    visit("output_width", self.output_width);
    visit("output_height", self.output_height);
    visit("render_scale", self.render_scale);
    visit("anisotropy", self.anisotropy);
    visit("upscaler", self.upscaler);
    visit("ray_tracing", self.ray_tracing);
    visit("ray_traced_shadows", self.ray_traced_shadows);
    visit("ray_traced_occlusion", self.ray_traced_occlusion);
    visit("ray_traced_reflections", self.ray_traced_reflections);
    visit("ray_traced_bounces", self.ray_traced_bounces);
    visit("path_tracing", self.path_tracing);
    visit("ray_reconstruction", self.ray_reconstruction);
    visit("fullscreen", self.fullscreen);
    visit("vsync", self.vsync);
    visit("fps_limit", self.fps_limit);
    visit("mouse_sensitivity", self.mouse_sensitivity);
    visit("mouse_invert_y", self.mouse_invert_y);
    visit("button_icons", self.button_icons);
    visit("last_device", self.last_device);
    visit("show_fps", self.show_fps);
    visit("skip_intros", self.skip_intros);
    visit("field_of_view", self.field_of_view);
    visit("hud_position", self.hud_position);
    visit("game_folder", self.game_folder);
}

std::string_view Trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == text.npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

void Parse(std::string_view text, bool& value) {
    value = text == "1" || text == "true";
}

void Parse(std::string_view text, std::string& value) {
    value = text;
}

template <typename T>
void Parse(std::string_view text, T& value) {
    T parsed{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (error == std::errc{}) {
        value = parsed;
    }
}

} // namespace

Settings::Size Settings::Output(Size monitor) const {
    if (output_width > 0 && output_height > 0) {
        return {output_width, output_height};
    }
    return monitor;
}

Settings::Size Settings::RenderSize(Size output) const {
    // Even sizes only: the engine makes half resolution targets from this.
    const int most = static_cast<int>(std::sqrt(MaxScenePixels / output.Aspect()));
    const int height = std::clamp(output.height * render_scale / 100, MinHeight, most) & ~1;
    const int width = static_cast<int>(std::lround(height * output.Aspect())) & ~1;
    return {width, height};
}

void Settings::Clamp() {
    if (output_width < 640 || output_width > 7680 || output_height < MinHeight ||
        output_height > MaxHeight) {
        output_width = output_height = 0;
    }
    output_width &= ~1;
    output_height &= ~1;
    render_scale = std::clamp(render_scale, 25, 200);
    anisotropy = std::clamp(anisotropy, 1, 16);
    upscaler = std::clamp<int>(upscaler, UpscalerAuto, UpscalerGame);
    ray_traced_shadows = std::clamp<int>(ray_traced_shadows, RaysOff, RaysUltra);
    ray_traced_occlusion = std::clamp<int>(ray_traced_occlusion, RaysOff, RaysUltra);
    ray_traced_reflections = std::clamp<int>(ray_traced_reflections, RaysOff, RaysUltra);
    ray_traced_bounces = std::clamp<int>(ray_traced_bounces, RaysOff, RaysUltra);
    path_tracing = std::clamp<int>(path_tracing, RaysOff, RaysUltra);
    vsync = std::clamp<int>(vsync, VsyncOff, VsyncFast);
    fps_limit = std::clamp(fps_limit, 30, 360);
    button_icons = std::clamp<int>(button_icons, IconsAuto, IconsPlayStation);
    last_device = std::clamp(last_device, 0, 2);
    hud_position = std::clamp<int>(hud_position, HudAtEdges, HudCentred);
    skip_intros = std::clamp<int>(skip_intros, PlayIntros, SkipLogosAndOpening);
    field_of_view = std::clamp(field_of_view, 80, 150);
    mouse_sensitivity =
        std::isfinite(mouse_sensitivity) ? std::clamp(mouse_sensitivity, 0.05f, 10.0f) : 1.0f;
}

void Settings::Load(const std::filesystem::path& file) {
    std::ifstream stream{file};
    for (std::string line; std::getline(stream, line);) {
        const std::string_view text = Trim(line);
        const auto equals = text.find('=');
        if (text.empty() || text.front() == '#' || equals == text.npos) {
            continue;
        }
        const auto key = Trim(text.substr(0, equals));
        const auto value = Trim(text.substr(equals + 1));
        VisitAll(*this, [&](std::string_view name, auto& member) {
            if (name == key) {
                Parse(value, member);
            }
        });
    }
    Clamp();
}

bool Settings::Save(const std::filesystem::path& file) const {
    // Write beside the file and swap it in, so that a crash cannot leave half a file.
    auto temporary = file;
    temporary += ".tmp";
    {
        std::ofstream stream{temporary, std::ios::trunc};
        VisitAll(*this, [&](std::string_view name, const auto& member) {
            stream << name << " = " << member << '\n';
        });
        if (!stream.flush()) {
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(temporary, file, error);
    return !error;
}

Settings& GetSettings() {
    static Settings settings;
    return settings;
}

StartSettings& GetStartSettings() {
    static StartSettings start;
    return start;
}

Settings::Size Settings::LargestRenderSize(Size output) {
    Settings largest;
    largest.render_scale = 200;
    return largest.RenderSize(output);
}

Settings::Size SceneSize() {
    return GetSettings().RenderSize(GetStartSettings().output);
}

float TextureLodBias() {
    if (GetSettings().upscaler == Settings::UpscalerGame) {
        return 0.0f;
    }
    const auto output_height = static_cast<float>(GetStartSettings().output.height);
    return std::min(0.0f, std::log2(static_cast<float>(SceneSize().height) / output_height));
}

static std::filesystem::path SettingsFile() {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "port.ini";
}

void LoadSettings() {
    GetSettings().Load(SettingsFile());
}

void SaveSettings() {
    if (!GetSettings().Save(SettingsFile())) {
        LOG_ERROR(Common, "Cannot write port.ini");
    }
}

} // namespace Port
