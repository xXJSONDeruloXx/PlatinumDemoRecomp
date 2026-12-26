// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_system.h>
#include <SDL3/SDL_video.h>

#include "port/chapters.h"
#include "port/menu.h"
#include "port/mouse.h"
#include "port/settings.h"
#include "port/test_input.h"
#include "video_core/renderdoc.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Port {

#ifdef _WIN32
namespace {

constexpr UINT TestMotion = WM_APP + 77;   ///< Pixels to the right and down.
constexpr UINT TestButton = WM_APP + 78;   ///< SDL mouse button, and whether it is down.
constexpr UINT TestPad = WM_APP + 79;      ///< One of the following and a value.
constexpr UINT TestText = WM_APP + 80;     ///< A character that was typed.
constexpr UINT TestPointer = WM_APP + 81;  ///< Where the pointer is in the window.
constexpr UINT TestChapter = WM_APP + 82;  ///< The number of a chapter to go to.
constexpr UINT TestCapture = WM_APP + 83;  ///< Saves what the player sees as a screenshot.
constexpr UINT TestSettings = WM_APP + 84; ///< Reads port.ini again.
constexpr WPARAM PadButton = 0x100;        ///< Plus the SDL button.
constexpr WPARAM PadAxis = 0x200;          ///< Plus the SDL axis.
constexpr WPARAM PadConnect = 0x300;       ///< The value has the vendor and the product, 0 unplugs.

SDL_Window* window{};
SDL_JoystickID pad_id{};
SDL_Joystick* pad{};
SDL_FPoint pointer{};

void ConnectPad(Uint32 kind) {
    if (pad) {
        SDL_CloseJoystick(pad);
        SDL_DetachVirtualJoystick(pad_id);
        pad = nullptr;
    }
    if (kind == 0) {
        return;
    }
    SDL_VirtualJoystickDesc description;
    SDL_INIT_INTERFACE(&description);
    description.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    description.vendor_id = static_cast<Uint16>(kind >> 16);
    description.product_id = static_cast<Uint16>(kind);
    description.naxes = SDL_GAMEPAD_AXIS_COUNT;
    description.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    description.name = "Test controller";
    pad_id = SDL_AttachVirtualJoystick(&description);
    pad = SDL_OpenJoystick(pad_id);
}

void OnPad(WPARAM what, LPARAM value) {
    if (what == PadConnect) {
        ConnectPad(static_cast<Uint32>(value));
    } else if (pad && what >= PadAxis) {
        SDL_SetJoystickVirtualAxis(pad, static_cast<int>(what - PadAxis),
                                   static_cast<Sint16>(value));
    } else if (pad && what >= PadButton) {
        SDL_SetJoystickVirtualButton(pad, static_cast<int>(what - PadButton), value != 0);
    }
}

void OnText(char32_t character) {
    // The event only points to its text, so that has to stay for a while.
    static std::array<std::array<char, 5>, 64> texts;
    static size_t next = 0;
    char* const text = texts[next++ % texts.size()].data();
    *SDL_UCS4ToUTF8(character, text) = 0;
    SDL_Event event{};
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.windowID = SDL_GetWindowID(window);
    event.text.text = text;
    SDL_PushEvent(&event);
}

bool SDLCALL OnMessage(void*, MSG* message) {
    switch (message->message) {
    case TestMotion:
        if (!Menu::IsOpen()) {
            Mouse::Add(static_cast<float>(static_cast<int>(message->wParam)),
                       static_cast<float>(static_cast<int>(message->lParam)));
        }
        return false;
    case TestButton: {
        SDL_Event event{};
        event.type = message->lParam ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = SDL_GetWindowID(window);
        event.button.button = static_cast<Uint8>(message->wParam);
        event.button.down = message->lParam != 0;
        event.button.clicks = 1;
        event.button.x = pointer.x;
        event.button.y = pointer.y;
        SDL_PushEvent(&event);
        return false;
    }
    case TestText:
        OnText(static_cast<char32_t>(message->wParam));
        return false;
    case TestPointer: {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = SDL_GetWindowID(window);
        event.motion.x = pointer.x = static_cast<float>(message->wParam);
        event.motion.y = pointer.y = static_cast<float>(message->lParam);
        SDL_PushEvent(&event);
        return false;
    }
    case TestChapter:
        Chapters::GoTo(static_cast<Chapters::Chapter>(message->wParam));
        return false;
    case TestCapture:
        VideoCore::RequestScreenshot(VideoCore::ScreenshotRequest::WithOverlays);
        return false;
    case TestSettings:
        LoadSettings();
        SaveSettings(); // Shows the harness what became of them.
        return false;
    case TestPad:
        OnPad(message->wParam, message->lParam);
        return false;
    default:
        return true;
    }
}

} // namespace

void ListenForTestInput(SDL_Window* window_) {
    window = window_;
    SDL_SetWindowsMessageHook(OnMessage, nullptr);
}
#else
void ListenForTestInput(SDL_Window*) {}
#endif

} // namespace Port
