// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <filesystem>
#include <string>

namespace Port {

/// Everything a player can change. Kept in port.ini in the user folder; the in-game menu edits it.
struct Settings {
    // Picture. A new output size applies the next time the game starts, the rest at once.
    int output_width = 0; ///< 0 uses the size of the monitor.
    int output_height = 0;
    int render_scale = 100; ///< Percent of the output height the 3D scene is drawn at.
    int anisotropy = 16;

    /// What smooths edges and, below 100 % render scale, restores detail.
    enum UpscalerKind {
        UpscalerAuto, ///< DLSS where it works, and FSR elsewhere.
        UpscalerDlss,
        UpscalerFsr,
        UpscalerGame, ///< The antialiasing of the game.
    };
    int upscaler = UpscalerAuto;

    bool ray_tracing = false; ///< Traces what the levels below ask for.
    enum RayLevel {
        RaysOff, ///< Leaves it to the game.
        RaysLow,
        RaysMedium,
        RaysHigh,
        RaysUltra,
    };
    int ray_traced_shadows = RaysHigh;     ///< Of the sun.
    int ray_traced_occlusion = RaysHigh;   ///< The soft shade in corners.
    int ray_traced_reflections = RaysHigh; ///< In water, and in what is wet or polished.
    int ray_traced_bounces = RaysHigh;     ///< Light that surfaces throw on others. Brings occlusion.
    int path_tracing = RaysOff;            ///< Takes the place of all four levels.
    bool ray_reconstruction = true;        ///< DLSS takes the noise out, where it can.

    /// Rays for each pixel at a level.
    static constexpr int NumRays(int level) {
        return level == RaysOff ? 0 : 1 << (level - 1);
    }
    static constexpr int NumPathRays(int level) {
        return std::array{0, 1, 1, 2, 4}[level];
    }
    static constexpr int NumPathBounces(int level) {
        return std::array{0, 1, 2, 3, 4}[level];
    }

    // Display. These can change while playing.
    bool fullscreen = true;
    enum VsyncKind {
        VsyncOff,
        VsyncOn,
        VsyncFast, ///< No tearing and no waiting: the monitor shows the newest finished picture.
    };
    int vsync = VsyncFast;
    int fps_limit = 60; ///< 30 is the pace of the console.

    // Mouse camera.
    float mouse_sensitivity = 1.0f;
    bool mouse_invert_y = false;

    /// Which buttons the game's prompts show.
    enum IconsKind {
        IconsAuto, ///< Those of the device that was used last.
        IconsKeyboard,
        IconsXbox,
        IconsPlayStation,
    };
    int button_icons = IconsAuto;
    int last_device = 0; ///< A Controls::Device: what was used last, also in the last game.

    bool show_fps = false;

    enum IntroKind {
        PlayIntros,
        SkipLogos,           ///< The warning and the logo before the title.
        SkipLogosAndOpening, ///< And the scene before the forest.
    };
    int skip_intros = PlayIntros;
    int field_of_view = 100; ///< In percent of what the game chooses, when the player has control.

    /// Where the game's interface goes in a picture that isn't 16:9.
    enum HudKind {
        HudAtEdges, ///< At the edges and in the corners of the picture.
        HudCentred, ///< Where it would be on a 16:9 screen in the middle.
    };
    int hud_position = HudAtEdges;

    std::string game_folder; ///< Where the player's copy of the demo is.

    struct Size {
        int width;
        int height;
        float Aspect() const {
            return static_cast<float>(width) / static_cast<float>(height);
        }
    };

    /// Pixels of a scene that fill the largest pool of render targets the engine can have.
    static constexpr int MaxScenePixels = 11'500'000;

    /// The size of the finished picture, with 0 resolved to the given monitor size.
    Size Output(Size monitor) const;

    /// Size the 3D scene is drawn at, as far as the engine's memory for pictures allows.
    Size RenderSize(Size output) const;

    /// That size at the highest render scale.
    static Size LargestRenderSize(Size output);

    /// Puts every value back into the range the game and runtime can handle.
    void Clamp();

    void Load(const std::filesystem::path& file);
    bool Save(const std::filesystem::path& file) const;
};

Settings& GetSettings();

/// The settings that the running game was started with. Some changes need a new start.
struct StartSettings {
    Settings settings;
    Settings::Size output; ///< Size of the finished picture.
};
StartSettings& GetStartSettings();

/// The size the running game should draw the 3D scene at.
Settings::Size SceneSize();

/// Upscalers expect textures as sharp as they would be at the size of the output.
float TextureLodBias();

/// Reads or writes port.ini in the user folder.
void LoadSettings();
void SaveSettings();

} // namespace Port
