// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <mutex>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_system.h>
#include <SDL3/SDL_video.h>

#include "port/menu.h"
#include "port/mouse.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Port {

namespace {

SDL_Window* window{};
std::mutex mutex;
Mouse::Motion collected{};
std::chrono::steady_clock::time_point last_taken{};

void Collect(float x, float y) {
    std::scoped_lock lock{mutex};
    collected.x += x;
    collected.y += y;
}

#ifdef _WIN32
/// Lets tools/harness use a mouse of its own without touching the real one.
constexpr UINT TestMotion = WM_APP + 77;
constexpr UINT TestButton = WM_APP + 78;

bool SDLCALL OnMessage(void*, MSG* message) {
    if (message->message == TestMotion) {
        if (!Menu::IsOpen()) {
            Collect(static_cast<float>(static_cast<int>(message->wParam)),
                    static_cast<float>(static_cast<int>(message->lParam)));
        }
        return false;
    }
    if (message->message == TestButton) {
        SDL_Event event{};
        event.type = message->lParam ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = SDL_GetWindowID(window);
        event.button.button = static_cast<Uint8>(message->wParam);
        event.button.down = message->lParam != 0;
        event.button.clicks = 1;
        SDL_PushEvent(&event);
        return false;
    }
    return true;
}
#endif

} // namespace

void Mouse::Start(SDL_Window* window_) {
    window = window_;
#ifdef _WIN32
    SDL_SetWindowsMessageHook(OnMessage, nullptr);
#endif
    Update();
}

bool Mouse::HandleEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (SDL_GetWindowRelativeMouseMode(window)) {
            Collect(event.motion.xrel, event.motion.yrel);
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

void Mouse::Update() {
    SDL_RunOnMainThread(
        [](void*) {
            Take();
            SDL_SetWindowRelativeMouseMode(window, !Menu::IsOpen());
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
