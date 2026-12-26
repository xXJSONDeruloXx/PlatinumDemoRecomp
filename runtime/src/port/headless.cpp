// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_messagebox.h>

#include "common/logging/log.h"
#include "port/game_folder.h"
#include "port/headless.h"

namespace Port {

namespace {

bool is_headless{};

} // namespace

void StartHeadless() {
    is_headless = true;
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy"); // Takes the sound at the usual speed.
#ifdef _WIN32
    _putenv_s("ALSOFT_DRIVERS", "null");
#endif
    // Only the controllers of the harness are left.
    for (const char* driver :
         {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_JOYSTICK_WGI,
          SDL_HINT_JOYSTICK_DIRECTINPUT, SDL_HINT_JOYSTICK_GAMEINPUT, SDL_HINT_XINPUT_ENABLED}) {
        SDL_SetHint(driver, "0");
    }
}

bool IsHeadless() {
    return is_headless;
}

void ShowError(const std::string& text) {
    LOG_ERROR(Frontend, "{}", text);
    if (!is_headless) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, AppName, text.c_str(), nullptr);
    }
}

} // namespace Port
