// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <mutex>
#include <vector>
#include <SDL3/SDL_gamepad.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "input/input_handler.h"
#include "port/controls.h"
#include "port/settings.h"

namespace Port::Controls {

namespace {

std::atomic<Device> last_device{Device::Keyboard};
bool was_used{};

struct Line {
    std::string text;
    std::string button; ///< Empty when this isn't a key for a button.
    std::string key;
};

std::mutex mutex;
std::vector<Line> lines;
std::atomic<std::uint32_t> version{};

constexpr Action AllActions[]{
    {"axis_left_y_minus", "Walk forward, accelerate"},
    {"axis_left_y_plus", "Walk back, brake"},
    {"axis_left_x_minus", "Walk left"},
    {"axis_left_x_plus", "Walk right"},
    {"l3", "Sprint"},
    {"cross", "Jump, confirm"},
    {"circle", "Attack, back"},
    {"square", "Dodge, defend"},
    {"triangle", "Warp, special action"},
    {"r3", "Lock on"},
    {"pad_up", "Weapon up"},
    {"pad_right", "Weapon right"},
    {"pad_down", "Weapon down"},
    {"pad_left", "Weapon left"},
    {"r2", "Accelerate (R2)"},
    {"l2", "Brake (L2)"},
    {"l1", "L1"},
    {"r1", "R1"},
    {"options", "Pause"},
    {"touchpad_center", "Touchpad"},
    {"axis_right_y_minus", "Look up"},
    {"axis_right_y_plus", "Look down"},
    {"axis_right_x_minus", "Look left"},
    {"axis_right_x_plus", "Look right"},
};

std::filesystem::path BindingsFile() {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "input_config" / "default.ini";
}

void AskForReload() {
    SDL_Event event{};
    event.type = SDL_EVENT_RELOAD_INPUTS;
    SDL_PushEvent(&event);
}

Line* FirstLine(const std::string& button) {
    const auto it = std::ranges::find(lines, button, &Line::button);
    return it == lines.end() ? nullptr : &*it;
}

Device DeviceOf(SDL_JoystickID id) {
    switch (SDL_GetGamepadTypeForID(id)) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return Device::PlayStation;
    default:
        return Device::Xbox;
    }
}

} // namespace

void NoteInput(const SDL_Event& event) {
    const auto use = [](Device device) {
        last_device = device;
        was_used = true;
        if (GetSettings().last_device != static_cast<int>(device)) {
            GetSettings().last_device = static_cast<int>(device);
            SaveSettings();
        }
    };
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_WHEEL:
        use(Device::Keyboard);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (std::abs(event.motion.xrel) + std::abs(event.motion.yrel) > 4) {
            use(Device::Keyboard);
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        use(DeviceOf(event.gbutton.which));
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (std::abs(static_cast<int>(event.gaxis.value)) > 12000) {
            use(DeviceOf(event.gaxis.which));
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        // Many leave a controller plugged in and play with the keyboard.
        if (!was_used && GetSettings().last_device != static_cast<int>(Device::Keyboard)) {
            last_device = DeviceOf(event.gdevice.which);
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (!SDL_HasGamepad()) {
            last_device = Device::Keyboard;
        }
        break;
    default:
        break;
    }
}

bool IsKeyboardInUse() {
    return last_device == Device::Keyboard;
}

Device ShownDevice() {
    switch (GetSettings().button_icons) {
    case Settings::IconsKeyboard:
        return Device::Keyboard;
    case Settings::IconsXbox:
        return Device::Xbox;
    case Settings::IconsPlayStation:
        return Device::PlayStation;
    default:
        return last_device;
    }
}

std::span<const Action> Actions() {
    return AllActions;
}

void LoadBindings() {
    std::scoped_lock lock{mutex};
    lines.clear();
    std::ifstream stream{BindingsFile()};
    for (std::string text; std::getline(stream, text);) {
        Line line{.text = text};
        std::erase_if(text, [](unsigned char c) { return std::isspace(c); });
        text = text.substr(0, text.find('#'));
        if (const auto equals = text.find('='); equals != text.npos) {
            const auto key = text.substr(equals + 1);
            if (Input::string_to_keyboard_key_map.contains(key) && key != "unmapped") {
                line.button = text.substr(0, equals);
                line.key = key;
            }
        }
        lines.push_back(std::move(line));
    }
    ++version;
}

std::uint32_t BindingsVersion() {
    return version;
}

std::string KeyOf(const std::string& button) {
    std::scoped_lock lock{mutex};
    const auto* line = FirstLine(button);
    return line ? line->key : std::string{};
}

void SetKey(const std::string& button, const std::string& key) {
    {
        std::scoped_lock lock{mutex};
        const auto change = [](Line& line, const std::string& to) {
            line.key = to;
            line.text = line.button + " = " + to;
        };
        auto* own = FirstLine(button);
        const std::string old = own ? own->key : std::string{};
        if (old == key) {
            return;
        }
        for (std::size_t i = 0; i < lines.size();) {
            auto& line = lines[i];
            if (line.key != key) {
                ++i;
            } else if (line.button != button && FirstLine(line.button) == &line && !old.empty()) {
                change(line, old);
                ++i;
            } else {
                lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        own = FirstLine(button);
        if (!own) {
            own = &lines.emplace_back(Line{.button = button});
        }
        change(*own, key);

        std::ofstream stream{BindingsFile(), std::ios::trunc};
        for (const auto& line : lines) {
            stream << line.text << '\n';
        }
        if (!stream.flush()) {
            LOG_ERROR(Input, "Cannot write the key bindings");
        }
        ++version;
    }
    AskForReload();
}

void ResetKeys() {
    // The runtime writes the default file when there is none.
    std::error_code error;
    std::filesystem::remove(BindingsFile(), error);
    AskForReload();
}

std::string PressedKey(const SDL_Event& event) {
    std::uint32_t code{};
    bool is_mouse = true;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        code = event.key.key;
        is_mouse = false;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        code = event.button.button;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.y == 0) {
            return {};
        }
        return event.wheel.y > 0 ? "mousewheelup" : "mousewheeldown";
    default:
        return {};
    }
    for (const auto& [name, value] : Input::string_to_keyboard_key_map) {
        const bool names_mouse = name.find("button") != name.npos;
        if (value == code && names_mouse == is_mouse && !name.starts_with("mousewheel")) {
            return name;
        }
    }
    return {};
}

} // namespace Port::Controls
