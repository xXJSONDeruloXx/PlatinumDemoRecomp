// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_video.h>
#include <fmt/format.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/file_sys/fs.h"
#include "emulator.h"
#include "imgui/imgui_layer.h"
#include "imgui/renderer/imgui_core.h"
#include "port/button_sheet.h"
#include "port/controls.h"
#include "port/dlss_files.h"
#include "port/guest_patches.h"
#include "port/menu.h"
#include "port/mouse.h"
#include "port/settings.h"
#include "port/test_input.h"
#include "port/upscaler.h"

namespace Port {

namespace {

std::atomic_bool is_open{};
std::atomic_bool ray_tracing_switched{}; ///< By its key, and the player wasn't told yet.
/// The button of the controller that the player is choosing a key for.
std::atomic<const char*> choosing_key_for{};
SDL_Window* window{};

constexpr ImU32 Backdrop = IM_COL32(4, 8, 16, 150);
constexpr ImU32 Panel = IM_COL32(10, 15, 26, 236);
constexpr ImU32 Line = IM_COL32(140, 190, 235, 70);
constexpr ImU32 Accent = IM_COL32(120, 200, 255, 255);
constexpr ImU32 Highlight = IM_COL32(90, 160, 220, 60);
constexpr ImU32 Bright = IM_COL32(240, 245, 250, 255);
constexpr ImU32 Dim = IM_COL32(160, 175, 190, 255);
constexpr ImU32 Warning = IM_COL32(255, 205, 110, 255);

constexpr std::array<Settings::Size, 14> CommonSizes{{
    {1280, 720},
    {1280, 800},
    {1600, 900},
    {1920, 1080},
    {1920, 1200},
    {2560, 1080},
    {2560, 1440},
    {2560, 1600},
    {3440, 1440},
    {3840, 1080},
    {3840, 1600},
    {3840, 2160},
    {5120, 1440},
    {5120, 2160},
}};

void RestartGame() {
    SaveSettings();
    SDL_RunOnMainThread(
        [](void*) {
            auto* mounts = Common::Singleton<Core::FileSys::MntPoints>::Instance();
            Common::Singleton<Core::Emulator>::Instance()->Restart(mounts->GetHostPath("/app0") /
                                                                   "eboot.bin");
        },
        nullptr, false);
}

void QuitGame() {
    SDL_Event event{.type = SDL_EVENT_QUIT};
    SDL_PushEvent(&event);
}

/// The menu works in units of a 1080 pixel high window.
class MenuLayer final : public ImGui::Layer {
public:
    bool ShouldKeepDrawing() override {
        return is_open;
    }

    void Draw() override {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        unit = std::min(display.y / 1080.0f, display.x / 1500.0f);
        ImGui::PushFont(nullptr, 100.0f);
        font_scale = ImGui::GetFontSize() / 100.0f;
        ImGui::PopFont();

        if (GetSettings().show_fps) {
            DrawFrameRate();
        }
        DrawHint(display);
        DrawRayTracingNotice();
        if (is_open != was_open) {
            was_open = is_open;
            if (was_open) {
                focus_first = true;
            } else {
                SaveSettings();
                Mouse::Update();
            }
        }
        if (was_open) {
            DrawMenu(display);
        }
    }

private:
    static const char* OpenHint() {
        switch (Controls::ShownDevice()) {
        case Controls::Device::Xbox:
            return "View + Menu";
        case Controls::Device::PlayStation:
            return "Share + Options";
        default:
            return "F1";
        }
    }

    void Font(float size) {
        ImGui::PushFont(nullptr, std::max(size * unit, 12.0f) / font_scale);
    }

    void Shadowed(ImDrawList* list, ImVec2 position, ImU32 color, const std::string& text) {
        const float offset = std::max(1.0f, 1.5f * unit);
        list->AddText({position.x + offset, position.y + offset}, IM_COL32(0, 0, 0, 200),
                      text.c_str());
        list->AddText(position, color, text.c_str());
    }

    void DrawFrameRate() {
        Font(26);
        Shadowed(ImGui::GetForegroundDrawList(), {16 * unit, 10 * unit}, Bright,
                 fmt::format("{:.0f} FPS", DebugState.Framerate));
        ImGui::PopFont();
    }

    void DrawHint(ImVec2 display) {
        constexpr double shown_for = 8.0;
        const double left = shown_for - ImGui::GetTime();
        if (left <= 0 || is_open) {
            return;
        }
        Font(26);
        const std::string text = std::string{OpenHint()} + ": settings";
        const float alpha = static_cast<float>(std::clamp(left, 0.0, 1.0));
        ImGui::GetForegroundDrawList()->AddText(
            {24 * unit, display.y - 56 * unit},
            IM_COL32(255, 255, 255, static_cast<int>(200 * alpha)), text.c_str());
        ImGui::PopFont();
    }

    void DrawRayTracingNotice() {
        if (ray_tracing_switched.exchange(false)) {
            notice_end = ImGui::GetTime() + 2.0;
        }
        if (ImGui::GetTime() >= notice_end || is_open) {
            return;
        }
        Font(26);
        Shadowed(ImGui::GetForegroundDrawList(), {16 * unit, 44 * unit}, Bright,
                 GetSettings().ray_tracing ? "Ray tracing: on" : "Ray tracing: off");
        ImGui::PopFont();
    }

    void DrawMenu(ImVec2 display) {
        const ImVec2 size{1180 * unit, 860 * unit};
        const ImVec2 corner{(display.x - size.x) / 2, (display.y - size.y) / 2};
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(display);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{0, 0});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, Backdrop);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, 0u);
        if (focus_first) {
            ImGui::SetNextWindowFocus();
        }
        ImGui::Begin("##port_menu", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
        list = ImGui::GetWindowDrawList();
        list->AddRectFilled(corner, {corner.x + size.x, corner.y + size.y}, Panel, 6 * unit);
        list->AddRect(corner, {corner.x + size.x, corner.y + size.y}, Line, 6 * unit);

        Font(40);
        list->AddText({corner.x + 48 * unit, corner.y + 34 * unit}, Bright, "Settings");
        ImGui::PopFont();
        DrawTabs(corner, size);
        list->AddLine({corner.x + 48 * unit, corner.y + 150 * unit},
                      {corner.x + size.x - 48 * unit, corner.y + 150 * unit}, Line);

        left = corner.x + 48 * unit;
        width = size.x - 96 * unit;
        const ImRect rows{{corner.x, corner.y + 152 * unit},
                          {corner.x + size.x, corner.y + size.y - 120 * unit}};
        ScrollRows(rows);
        cursor = rows.Min.y + 18 * unit - scroll;
        ImGui::PushClipRect(rows.Min, rows.Max, true);
        description.clear();
        first_row = true;
        row_count = 0;
        focus_again = std::exchange(focus_row, -1);
        has_focused_row = false;
        Font(27);
        switch (tab) {
        case Picture:
            DrawPicture();
            break;
        case Display:
            DrawDisplay();
            break;
        case Control:
            DrawControls();
            break;
        case Keys:
            DrawKeys();
            break;
        case Game:
            DrawGame();
            break;
        default:
            break;
        }
        ImGui::PopFont();
        ImGui::PopClipRect();
        rows_height = cursor + scroll - rows.Min.y;
        if (!focus_first && !has_focused_row) {
            // The chosen row is gone. Choose the one that took its place.
            focus_row = std::min(focused_index, row_count - 1);
        }
        WrapAround();
        DrawFooter(corner, size);

        // The first press only leaves the way it was opened, so wait for a new one.
        if (!focus_first && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                             ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))) {
            is_open = false;
        }
        focus_first = false;
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);
    }

    void DrawTabs(ImVec2 corner, ImVec2 size) {
        static constexpr std::array names{"Picture", "Display", "Controls", "Keys", "Game"};
        const auto change = [&](int to) {
            tab = (to + NumTabs) % NumTabs;
            focus_first = true;
            scroll = 0;
        };
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) ||
            ImGui::IsKeyPressed(ImGuiKey_E, false) ||
            (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && !ImGui::GetIO().KeyShift)) {
            change(tab + 1);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Q, false) ||
            (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && ImGui::GetIO().KeyShift)) {
            change(tab - 1);
        }
        Font(28);
        float x = corner.x + 48 * unit;
        const float y = corner.y + 104 * unit;
        for (int i = 0; i < NumTabs; ++i) {
            const ImVec2 text = ImGui::CalcTextSize(names[i]);
            const ImRect area{{x - 8 * unit, y - 6 * unit},
                              {x + text.x + 8 * unit, y + text.y + 12 * unit}};
            const bool hovered = area.Contains(ImGui::GetIO().MousePos);
            if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && tab != i) {
                change(i);
            }
            list->AddText({x, y}, i == tab ? Bright : hovered ? Accent : Dim, names[i]);
            if (i == tab) {
                list->AddRectFilled({x, y + text.y + 6 * unit},
                                    {x + text.x, y + text.y + 9 * unit}, Accent);
            }
            x += text.x + 48 * unit;
        }
        ImGui::PopFont();
        const auto device = Controls::ShownDevice();
        const char* hint = device == Controls::Device::Keyboard ? "Q / E"
                           : device == Controls::Device::Xbox   ? "LB / RB"
                                                                : "L1 / R1";
        Font(21);
        const ImVec2 small = ImGui::CalcTextSize(hint);
        list->AddText({corner.x + size.x - 48 * unit - small.x, y + 5 * unit}, Dim, hint);
        ImGui::PopFont();
    }

    void DrawFooter(ImVec2 corner, ImVec2 size) {
        const float y = corner.y + size.y - 118 * unit;
        list->AddLine({left, y}, {left + width, y}, Line);
        Font(23);
        list->AddText(nullptr, 0.0f, {left, y + 16 * unit}, Dim, description.c_str(), nullptr,
                      width);
        ImGui::PopFont();
        Font(21);
        const auto device = Controls::ShownDevice();
        const std::string help =
            device == Controls::Device::Keyboard
                ? "Arrows or mouse: choose and change     Esc: close"
                : fmt::format("D-pad: choose and change     {}: close",
                              device == Controls::Device::Xbox ? "B" : "Circle");
        list->AddText({left, corner.y + size.y - 36 * unit}, IM_COL32(120, 135, 150, 255),
                      help.c_str());
        ImGui::PopFont();
    }

    /// Moves the rows with the wheel, and so that the chosen one can be seen.
    void ScrollRows(const ImRect& rows) {
        const float most = std::max(0.0f, rows_height - rows.GetHeight() + 10 * unit);
        scroll -= ImGui::GetIO().MouseWheel * 108 * unit;
        if (focused_row.GetHeight() > 0) {
            scroll += std::max(0.0f, focused_row.Max.y - rows.Max.y + 10 * unit);
            scroll -= std::max(0.0f, rows.Min.y - focused_row.Min.y + 18 * unit);
            focused_row = {};
        }
        scroll = std::clamp(scroll, 0.0f, most);
        if (most > 0) {
            const float x = rows.Max.x - 22 * unit;
            const float length = rows.GetHeight() * rows.GetHeight() / rows_height;
            const float y = rows.Min.y + (rows.GetHeight() - length) * scroll / most;
            list->AddRectFilled({x, y}, {x + 4 * unit, y + length}, Line, 2 * unit);
        }
    }

    /// From the first row up to the last one, and from the last one down to the first.
    void WrapAround() {
        const auto pressed = [](std::initializer_list<ImGuiKey> keys) {
            return std::ranges::any_of(
                keys, [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); });
        };
        if (last_focused == first_id &&
            pressed({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp})) {
            ImGui::SetFocusID(last_id, ImGui::GetCurrentWindow());
        } else if (last_focused == last_id &&
                   pressed({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown,
                            ImGuiKey_GamepadLStickDown})) {
            ImGui::SetFocusID(first_id, ImGui::GetCurrentWindow());
        }
    }

    struct Row {
        int change = 0; ///< -1 or 1 when the player asks for the previous or next value.
        bool pressed = false;
        ImRect area;
        bool focused = false;
    };

    Row DrawRow(const char* label, const std::string& value, const char* about, bool has_values) {
        const float height = 52 * unit;
        Row row;
        row.area = {{left, cursor}, {left + width, cursor + height}};
        cursor += height + 2 * unit;
        ImGui::SetCursorScreenPos(row.area.Min);
        row.pressed = ImGui::InvisibleButton(label, {width, height}, ImGuiButtonFlags_EnableNav);
        const ImGuiID id = ImGui::GetItemID();
        const int index = row_count++;
        if ((focus_first && first_row) || index == focus_again) {
            ImGui::FocusItem();
        }
        if (first_row) {
            first_id = id;
        }
        last_id = id;
        first_row = false;
        const auto& io = ImGui::GetIO();
        const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_NoNavOverride);
        if (hovered && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
            ImGui::SetFocusID(id, ImGui::GetCurrentWindow());
        }
        row.focused = ImGui::IsItemFocused();
        has_focused_row |= id == last_focused || row.focused;
        if (row.focused) {
            if (id != last_focused && !hovered) {
                focused_row = row.area;
            }
            last_focused = id;
            focused_index = index;
            description = about;
            list->AddRectFilled(row.area.Min, row.area.Max, Highlight, 4 * unit);
            list->AddRectFilled(row.area.Min, {row.area.Min.x + 4 * unit, row.area.Max.y}, Accent,
                                2 * unit);
        }
        const float text_y = row.area.Min.y + (height - ImGui::GetFontSize()) / 2;
        list->AddText({left + 20 * unit, text_y}, row.focused ? Bright : Dim, label);
        if (!has_values) {
            return row;
        }

        // The value sits between two arrows, which can also be clicked.
        const float value_left = left + width * 0.5f;
        const float value_right = left + width - 16 * unit;
        const ImVec2 value_size = ImGui::CalcTextSize(value.c_str());
        list->AddText({(value_left + value_right - value_size.x) / 2, text_y},
                      row.focused ? Bright : Dim, value.c_str());
        const float arrow = 34 * unit;
        const float middle = (row.area.Min.y + row.area.Max.y) / 2;
        const float half = 8 * unit;
        const auto arrow_color = [&](bool over) { return over || row.focused ? Accent : Dim; };
        const bool over_left = hovered && io.MousePos.x >= value_left && //
                               io.MousePos.x < value_left + arrow * 2;
        const bool over_right = hovered && io.MousePos.x >= value_right - arrow * 2;
        list->AddTriangleFilled({value_left + half, middle}, {value_left + half * 2.4f, middle - half},
                                {value_left + half * 2.4f, middle + half}, arrow_color(over_left));
        list->AddTriangleFilled(
            {value_right - half, middle}, {value_right - half * 2.4f, middle + half},
            {value_right - half * 2.4f, middle - half}, arrow_color(over_right));
        if (row.pressed) {
            const bool by_mouse = hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
            row.change = by_mouse && over_left ? -1 : 1;
        }
        if (row.focused) {
            const auto held = [](std::initializer_list<ImGuiKey> keys) {
                return std::ranges::any_of(
                    keys, [](ImGuiKey key) { return ImGui::IsKeyPressed(key, true); });
            };
            if (held({ImGuiKey_LeftArrow, ImGuiKey_A, ImGuiKey_GamepadDpadLeft,
                      ImGuiKey_GamepadLStickLeft})) {
                row.change = -1;
            }
            if (held({ImGuiKey_RightArrow, ImGuiKey_D, ImGuiKey_GamepadDpadRight,
                      ImGuiKey_GamepadLStickRight})) {
                row.change = 1;
            }
        }
        return row;
    }

    /// One of a few named values.
    bool Choice(const char* label, int& index, const std::vector<std::string>& names,
                const char* about) {
        const int count = static_cast<int>(names.size());
        index = std::clamp(index, 0, count - 1);
        const Row row = DrawRow(label, names[index], about, true);
        if (row.change == 0) {
            return false;
        }
        index = (index + row.change + count) % count;
        return true;
    }

    bool Toggle(const char* label, bool& value, const char* about) {
        const Row row = DrawRow(label, value ? "On" : "Off", about, true);
        if (row.change != 0) {
            value = !value;
        }
        return row.change != 0;
    }

    template <typename T>
    bool Slider(const char* label, T& value, T low, T high, T step, const std::string& text,
                const char* about) {
        const Row row = DrawRow(label, text, about, true);
        const float bar_left = left + width * 0.5f + 60 * unit;
        const float bar_right = left + width - 76 * unit;
        const float y = row.area.Max.y - 7 * unit;
        const float part = static_cast<float>(value - low) / static_cast<float>(high - low);
        list->AddRectFilled({bar_left, y}, {bar_right, y + 3 * unit}, Line);
        list->AddRectFilled({bar_left, y},
                            {bar_left + (bar_right - bar_left) * std::clamp(part, 0.0f, 1.0f),
                             y + 3 * unit},
                            row.focused ? Accent : Dim);

        // Dragging along the bar.
        const auto& io = ImGui::GetIO();
        const float mouse = (io.MousePos.x - bar_left) / (bar_right - bar_left);
        if (row.focused && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
            row.area.Contains(io.MouseClickedPos[0]) && io.MouseClickedPos[0].x > bar_left &&
            io.MouseClickedPos[0].x < bar_right) {
            const float wanted = static_cast<float>(low) + std::clamp(mouse, 0.0f, 1.0f) *
                                                               static_cast<float>(high - low);
            value = static_cast<T>(std::round(wanted / static_cast<float>(step))) * step;
            return true;
        }
        if (row.change == 0 || (row.pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                                io.MousePos.x > bar_left && io.MousePos.x < bar_right)) {
            return false;
        }
        value = std::clamp<T>(value + static_cast<T>(row.change) * step, low, high);
        return true;
    }

    bool Button(const char* label, const char* about) {
        return DrawRow(label, "", about, false).pressed;
    }

    void Note(ImU32 color, const std::string& text) {
        list->AddText(nullptr, 0.0f, {left + 20 * unit, cursor + 14 * unit}, color, text.c_str(),
                      nullptr, width - 40 * unit);
        cursor += ImGui::CalcTextSize(text.c_str(), nullptr, false, width - 40 * unit).y +
                  28 * unit;
    }

    static std::string Name(Settings::Size size) {
        return fmt::format("{} x {}", size.width, size.height);
    }

    void DrawPicture() {
        auto& settings = GetSettings();
        const auto monitor = MonitorSize();

        std::vector<Settings::Size> sizes{{0, 0}};
        sizes.insert(sizes.end(), CommonSizes.begin(), CommonSizes.end());
        const Settings::Size chosen{settings.output_width, settings.output_height};
        const auto same = [&](Settings::Size size) {
            return size.width == chosen.width && size.height == chosen.height;
        };
        if (std::ranges::none_of(sizes, same)) {
            sizes.push_back(chosen);
        }
        std::vector<std::string> names;
        for (const auto size : sizes) {
            names.push_back(size.width ? Name(size)
                                       : fmt::format("Monitor ({})", Name(monitor)));
        }
        int index = static_cast<int>(std::ranges::find_if(sizes, same) - sizes.begin());
        if (Choice("Resolution", index, names,
                   "Size of the finished picture. Any shape works, ultrawide included. Applies "
                   "after a restart.")) {
            settings.output_width = sizes[index].width;
            settings.output_height = sizes[index].height;
        }

        const auto scene = settings.RenderSize(settings.Output(monitor));
        Slider("Render scale", settings.render_scale, 25, 200, 5,
               fmt::format("{} %  ({})", settings.render_scale, Name(scene)),
               "Size the 3D scene is drawn at. Less is faster, and DLSS or FSR restores the "
               "detail. More is sharper.");

        Choice("Upscaling and antialiasing", settings.upscaler,
               {"Automatic", "NVIDIA DLSS", "AMD FSR", "Game's own"},
               "What smooths edges and fills in detail below 100 % render scale. Automatic takes "
               "DLSS where it works and FSR elsewhere.");
        const bool wants_dlss = settings.upscaler == Settings::UpscalerAuto ||
                                settings.upscaler == Settings::UpscalerDlss;
        DrawDlssDownload(IsDlssMissing() && wants_dlss, "Get DLSS from NVIDIA...",
                         "Your graphics card can use it, but its license doesn't allow this program "
                         "to bring it along. Until then FSR is used.");

        Toggle("Ray tracing", settings.ray_tracing,
               "Traces light in place of the game's own tricks. Needs a graphics card with ray "
               "tracing. F9 does the same.");
        const std::vector<std::string> ray_levels{"Off", "Low", "Medium", "High", "Ultra"};
        if (settings.ray_tracing) {
            Choice("Path tracing", settings.path_tracing, ray_levels,
                   "Follows light all the way: from the sun, the sky and the lamps, off one thing "
                   "onto the next. Takes the place of the settings below. Higher levels follow it "
                   "for longer. For very fast graphics cards.");
        }
        if (settings.ray_tracing && HasReconstruction()) {
            Toggle("DLSS Ray Reconstruction", settings.ray_reconstruction,
                   "Lets DLSS take the noise out of traced light. Reflections and shadows get "
                   "sharper and follow faster.");
        } else if (settings.ray_tracing) {
            DrawDlssDownload(IsReconstructionMissing(), "Get DLSS Ray Reconstruction...",
                             "Shows traced light sharper and with less noise. It is one more file "
                             "from NVIDIA.");
        }
        if (settings.ray_tracing && settings.path_tracing == Settings::RaysOff) {
            Choice("Traced shadows", settings.ray_traced_shadows, ray_levels,
                   "Of the sun and the lamps. Sharp at your feet and softer further away. Higher "
                   "levels have less noise.");
            Choice("Traced ambient occlusion", settings.ray_traced_occlusion, ray_levels,
                   "The soft shade in corners and under things. Higher levels have less noise.");
            Choice("Traced reflections", settings.ray_traced_reflections, ray_levels,
                   "Water and wet ground also mirror what is not on the screen. Higher levels have "
                   "less noise.");
            Choice("Traced bounced light", settings.ray_traced_bounces, ray_levels,
                   "What the sun shines on lights up what is around it, in its own color. Includes "
                   "ambient occlusion.");
        }

        static constexpr std::array levels{1, 2, 4, 8, 16};
        int level = static_cast<int>(std::ranges::lower_bound(levels, settings.anisotropy) -
                                     levels.begin());
        if (Choice("Anisotropic filtering", level, {"Off", "2x", "4x", "8x", "16x"},
                   "Keeps the ground sharp in the distance.")) {
            settings.anisotropy = levels[level];
        }
        DrawRestart();
    }

    /// DLSS can't come with the port, so the player can get it from here.
    void DrawDlssDownload(bool is_missing, const char* label, const char* hint) {
        if (!is_missing) {
            return;
        }
        if (DlssFiles::GetState() == DlssFiles::State::Downloading) {
            Note(Accent, fmt::format("Downloading DLSS: {:.0f} %", DlssFiles::Progress() * 100));
            return;
        }
        if (DlssFiles::GetState() == DlssFiles::State::Failed) {
            Note(Warning, fmt::format("DLSS was not downloaded. {}", DlssFiles::Problem()));
        }
        if (!shows_dlss_license) {
            shows_dlss_license = Button(label, hint);
            return;
        }
        Note(Dim, "DLSS is made by NVIDIA and has a license of its own.");
        if (Button("Read NVIDIA's license", "Opens it in your browser.")) {
            SDL_RunOnMainThread([](void*) { SDL_OpenURL(DlssFiles::LicenseUrl); }, nullptr, false);
        }
        if (Button("Accept the license and download",
                   fmt::format("Downloads what is missing from NVIDIA's page on github.com, about "
                               "{} MB. It is used at once.",
                               (DlssFiles::MissingSize() + 500'000) / 1'000'000)
                       .c_str())) {
            shows_dlss_license = false;
            DlssFiles::Download();
        }
    }

    void DrawDisplay() {
        auto& settings = GetSettings();
        if (Toggle("Fullscreen", settings.fullscreen, "Covers the monitor without a border.")) {
            SDL_RunOnMainThread(
                [](void*) { SDL_SetWindowFullscreen(window, GetSettings().fullscreen); }, nullptr,
                false);
        }
        Choice("VSync", settings.vsync, {"Off", "On", "Fast"},
               "Off has the least delay but tears. On waits for the monitor. Fast shows the "
               "newest finished picture without tearing.");

        Slider("Field of view", settings.field_of_view, 80, 150, 5,
               fmt::format("{} %", settings.field_of_view),
               "How much the camera behind the player sees. Scenes keep the view they were made "
               "with.");

        static constexpr std::array rates{30,  40,  50,  60,  72,  75,  90,  100,
                                          120, 144, 165, 180, 200, 240, 300, 360};
        int rate = static_cast<int>(std::ranges::lower_bound(rates, settings.fps_limit) -
                                    rates.begin());
        std::vector<std::string> names;
        for (const int value : rates) {
            names.push_back(value == 30 ? "30 (console)" : std::to_string(value));
        }
        if (Choice("Frame rate limit", rate, names,
                   "The game keeps its speed at any frame rate.")) {
            settings.fps_limit = rates[rate];
        }
        Choice("Interface position", settings.hud_position, {"Screen edges", "Centred 16:9"},
               "For ultrawide and other pictures that aren't 16:9: puts the weapons, the crystals "
               "and the rest into the corners, or keeps them closer together.");
        Toggle("Show frame rate", settings.show_fps, "In the top left corner. F10 does the same.");
    }

    void DrawControls() {
        auto& settings = GetSettings();
        Slider("Mouse sensitivity", settings.mouse_sensitivity, 0.1f, 5.0f, 0.05f,
               fmt::format("{:.2f}", settings.mouse_sensitivity),
               "The mouse turns the camera directly, without the delay of a stick.");
        Toggle("Invert mouse up and down", settings.mouse_invert_y,
               "Moving the mouse forward looks down.");
        Choice("Button prompts", settings.button_icons,
               {"Automatic", "Keyboard and mouse", "Xbox", "PlayStation"},
               "Which buttons the game shows. Automatic follows what was used last.");
    }

    void DrawKeys() {
        const char* choosing = choosing_key_for;
        for (const auto& action : Controls::Actions()) {
            const Row row = DrawRow(action.label, "",
                                    "Press Enter or click, then press the new key or mouse button. "
                                    "If something else used it, the two change places.",
                                    false);
            if (row.pressed && !choosing) {
                choosing_key_for = choosing = action.button;
            }
            const bool is_chosen = choosing == action.button;
            const auto key = Controls::KeyOf(action.button);
            const std::string text = is_chosen ? "Press a key, or Esc to cancel" : KeyLabel(key);
            list->AddText({left + width * 0.5f,
                           (row.area.Min.y + row.area.Max.y - ImGui::GetFontSize()) / 2},
                          is_chosen ? Warning : row.focused ? Bright : Dim, text.c_str());
        }
        if (Button("Reset all keys", "Brings back the keys that the game started with.")) {
            Controls::ResetKeys();
        }
    }

    void DrawGame() {
        if (Button("Resume", "Close this menu.")) {
            is_open = false;
        }
        Choice("Intros", GetSettings().skip_intros,
               {"Play", "Skip the logos", "Skip logos and opening"},
               "What to skip when the game starts: the warning and the logo, and also the scene "
               "before the forest.");
        if (Button("Restart the game",
                   "Starts the game again with the settings as they are now. Progress since the "
                   "last save is lost.")) {
            RestartGame();
        }
        if (Button("Quit to desktop", "Progress since the last save is lost.")) {
            QuitGame();
        }
    }

    void DrawRestart() {
        const auto& settings = GetSettings();
        const auto& started_with = GetStartSettings().settings;
        if (settings.output_width == started_with.output_width &&
            settings.output_height == started_with.output_height) {
            return;
        }
        Note(Warning, "The new resolution applies when the game starts again.");
        if (Button("Restart the game now", "Progress since the last save is lost.")) {
            RestartGame();
        }
    }

    enum Tab { Picture, Display, Control, Keys, Game, NumTabs };

    int tab = Picture;
    bool was_open{};
    double notice_end{};
    bool focus_first{};
    bool first_row{};
    int row_count{};
    int focused_index{};
    int focus_again = -1; ///< The row to choose in this frame.
    int focus_row = -1;   ///< The one to choose in the next.
    bool has_focused_row{};
    float unit = 1;
    float font_scale = 1;
    float left{};
    float width{};
    float cursor{};
    float scroll{};
    float rows_height{};
    bool shows_dlss_license{};
    ImRect focused_row{}; ///< Set when another row was chosen without the mouse.
    ImGuiID last_focused{};
    ImGuiID first_id{};
    ImGuiID last_id{};
    ImDrawList* list{};
    std::string description;
};

} // namespace

void Menu::Start(SDL_Window* window_) {
    window = window_;
    Mouse::Start(window);
    ListenForTestInput(window);
    static MenuLayer layer;
    ImGui::Layer::AddLayer(&layer);
}

bool Menu::IsOpen() {
    return is_open;
}

/// Takes the key that the player presses for something in the list of keys.
static bool ChooseKey(const SDL_Event& event) {
    const char* button = choosing_key_for;
    if (!button) {
        return false;
    }
    if (!is_open || event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        choosing_key_for = nullptr;
        return is_open;
    }
    const std::string key = Controls::PressedKey(event);
    if (key.empty()) {
        return event.type == SDL_EVENT_KEY_DOWN;
    }
    choosing_key_for = nullptr;
    if (key != "escape" && key != "f1" && key != "f9") {
        Controls::SetKey(button, key);
    }
    return true;
}

bool Menu::HandleEvent(SDL_Event& event) {
    Controls::NoteInput(event);
    if ((event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) &&
        !event.key.windowID) {
        // Keys that the test harness sends while another window is in front.
        event.key.windowID = SDL_GetWindowID(window);
    }
    if (ChooseKey(event)) {
        return true;
    }
    const auto toggle = [] {
        is_open = !is_open;
        Mouse::Update();
        return true;
    };
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_F1 && !event.key.repeat) {
            return toggle();
        }
        if (event.key.key == SDLK_F9 && !event.key.repeat && !is_open) {
            GetSettings().ray_tracing = !GetSettings().ray_tracing;
            ray_tracing_switched = true;
            SaveSettings();
            return true;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        const auto button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_BACK || button == SDL_GAMEPAD_BUTTON_START) {
            const auto other = button == SDL_GAMEPAD_BUTTON_BACK ? SDL_GAMEPAD_BUTTON_START
                                                                 : SDL_GAMEPAD_BUTTON_BACK;
            auto* gamepad = SDL_GetGamepadFromID(event.gbutton.which);
            if (gamepad && SDL_GetGamepadButton(gamepad, other)) {
                return toggle();
            }
        }
        break;
    }
    default:
        break;
    }
    if (!is_open) {
        return Mouse::HandleEvent(event);
    }

    switch (event.type) {
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        // Let go of the sticks and triggers in the game.
        ImGui::Core::ProcessEvent(&event);
        event.gaxis.value = 0;
        return false;
    case SDL_EVENT_KEY_DOWN:
        ImGui::Core::ProcessEvent(&event);
        return true;
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        ImGui::Core::ProcessEvent(&event);
        return true;
    default:
        return false; // The game has to see what is released.
    }
}

} // namespace Port
