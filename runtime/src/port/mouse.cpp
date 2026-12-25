// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <mutex>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>

#include "imgui/renderer/imgui_core.h"
#include "port/menu.h"
#include "port/mouse.h"

namespace Port {

namespace {

SDL_Window* window{};
std::mutex mutex;
Mouse::Motion collected{};
std::chrono::steady_clock::time_point last_taken{};

} // namespace

void Mouse::Start(SDL_Window* window_) {
    window = window_;
    Update();
}

bool Mouse::HandleEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (SDL_GetWindowRelativeMouseMode(window)) {
            Add(event.motion.xrel, event.motion.yrel);
            return true;
        }
        return false;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        Update();
        return false;
    default:
        return false;
    }
}

void Mouse::Add(float x, float y) {
    std::scoped_lock lock{mutex};
    collected.x += x;
    collected.y += y;
}

void Mouse::Update() {
    SDL_RunOnMainThread(
        [](void*) {
            Take();
            // Dialogs like the one that asks for a name can be clicked.
            const bool has_pointer = Menu::IsOpen() || ImGui::Core::IsGamepadInputCaptured();
            SDL_SetWindowRelativeMouseMode(window, !has_pointer);
        },
        nullptr, false);
}

bool Mouse::IsHeld() {
    return SDL_GetWindowRelativeMouseMode(window);
}

Mouse::Motion Mouse::Take() {
    std::scoped_lock lock{mutex};
    const auto now = std::chrono::steady_clock::now();
    const bool is_fresh = now - last_taken < std::chrono::milliseconds{250};
    const Motion motion = is_fresh ? collected : Motion{};
    collected = {};
    last_taken = now;
    return motion;
}

} // namespace Port
