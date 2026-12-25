// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <string>

namespace Port {

/// Everything a player can change. Kept in port.ini in the user folder; the in-game menu edits it.
struct Settings {
    // Picture. Changes to these apply the next time the game starts, because the engine creates its
    // render targets once.
    int output_width = 0; ///< 0 uses the size of the monitor.
    int output_height = 0;
    int render_scale = 100; ///< Percent of the output height the 3D scene is drawn at.
    int anisotropy = 16;

    /// What smooths edges and, below 100 % render scale, restores detail. Can change while playing.
    enum UpscalerKind {
        UpscalerAuto, ///< DLSS where it works, and FSR elsewhere.
        UpscalerDlss,
        UpscalerFsr,
        UpscalerGame, ///< The antialiasing of the game.
    };
    int upscaler = UpscalerAuto;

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

    bool show_fps = false;

    std::string game_folder; ///< Where the player's copy of the demo is.

    struct Size {
        int width;
        int height;
        float Aspect() const {
            return static_cast<float>(width) / static_cast<float>(height);
        }
    };

    /// The size of the finished picture, with 0 resolved to the given monitor size.
    Size Output(Size monitor) const;

    /// Height the 3D scene is drawn at. The engine derives the width from the aspect ratio.
    Size RenderSize(Size output) const;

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

/// Upscalers expect textures as sharp as they would be at the size of the output.
float TextureLodBias();

/// Reads or writes port.ini in the user folder.
void LoadSettings();
void SaveSettings();

} // namespace Port
