// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_messagebox.h>
#include <fmt/format.h>

#include "common/path_util.h"
#include "core/file_format/psf.h"
#include "port/game_folder.h"
#include "port/headless.h"
#include "port/settings.h"

namespace Port {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view TitleId = "CUSA04568";

fs::path FromUtf8(const char* text) {
    return fs::path{reinterpret_cast<const char8_t*>(text)};
}

/// Says what is wrong with the folder, or nothing when it holds the demo.
std::string FindProblem(const fs::path& folder) {
    std::error_code error;
    if (!fs::is_regular_file(folder / "eboot.bin", error)) {
        return "There is no eboot.bin in this folder. Pick the folder that holds the extracted "
               "files of the demo.";
    }
    PSF info;
    if (!fs::is_regular_file(folder / "sce_sys" / "param.sfo", error) ||
        !info.Open(folder / "sce_sys" / "param.sfo")) {
        return "The file sce_sys\\param.sfo is missing in this folder. The copy of the demo is not "
               "complete.";
    }
    const auto id = info.GetString("TITLE_ID").value_or("unknown");
    if (id != TitleId) {
        return fmt::format("This is {} ({}). This program only plays the Platinum Demo of Final "
                           "Fantasy XV, {}.",
                           info.GetString("TITLE").value_or("something else"), id, TitleId);
    }
    return {};
}

/// Players may pick a folder that only holds the folder with the game.
fs::path LookInside(const fs::path& folder) {
    std::error_code error;
    if (fs::exists(folder / "eboot.bin", error)) {
        return folder;
    }
    for (const char* const name : {"CUSA04568", "app0", "game"}) {
        if (fs::exists(folder / name / "eboot.bin", error)) {
            return folder / name;
        }
    }
    return folder;
}

void Remember(const fs::path& folder) {
    auto& kept = GetSettings().game_folder;
    const auto text = Common::FS::PathToUTF8String(folder);
    if (kept != text) {
        kept = text;
        SaveSettings();
    }
}

/// True when the player wants to pick a folder.
bool AskToPick(const std::string& text) {
    if (IsHeadless()) {
        ShowError(text);
        return false;
    }
    constexpr std::array buttons{
        SDL_MessageBoxButtonData{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"},
        SDL_MessageBoxButtonData{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Pick the folder..."},
    };
    const SDL_MessageBoxData box{
        .flags = SDL_MESSAGEBOX_INFORMATION,
        .title = AppName,
        .message = text.c_str(),
        .numbuttons = static_cast<int>(buttons.size()),
        .buttons = buttons.data(),
    };
    int pressed = 0;
    return SDL_ShowMessageBox(&box, &pressed) && pressed == 1;
}

std::optional<fs::path> PickFolder() {
    struct Answer {
        std::atomic_bool given{};
        std::optional<fs::path> folder;
    } answer;
    const auto take = [](void* data, const char* const* files, int) {
        auto& answer = *static_cast<Answer*>(data);
        if (files && files[0]) {
            answer.folder = FromUtf8(files[0]);
        }
        answer.given = true;
    };
    SDL_ShowOpenFolderDialog(take, &answer, nullptr, nullptr, false);
    while (!answer.given) {
        SDL_Event event;
        SDL_WaitEventTimeout(&event, 20);
    }
    return answer.folder;
}

} // namespace

std::optional<fs::path> UseGameFolder(const fs::path& folder) {
    const fs::path game = LookInside(folder);
    if (const auto problem = FindProblem(game); !problem.empty()) {
        ShowError(problem);
        return std::nullopt;
    }
    Remember(game);
    return game / "eboot.bin";
}

std::optional<fs::path> FindGame() {
    const char* const base = SDL_GetBasePath();
    const fs::path beside = base ? FromUtf8(base) : fs::path{};
    for (const fs::path& folder :
         {FromUtf8(GetSettings().game_folder.c_str()), beside, beside / "game"}) {
        if (folder.empty()) {
            continue;
        }
        if (const fs::path game = LookInside(folder); FindProblem(game).empty()) {
            Remember(game);
            return game / "eboot.bin";
        }
    }

    SDL_InitSubSystem(SDL_INIT_VIDEO); // Counted: the game window starts it again.
    std::string text = "This program needs your own copy of the Final Fantasy XV Platinum Demo for "
                       "PlayStation 4 (CUSA04568).\n\nPick the folder with its extracted files: "
                       "the one that holds eboot.bin.";
    while (AskToPick(text)) {
        const auto picked = PickFolder();
        if (!picked) {
            continue;
        }
        const fs::path game = LookInside(*picked);
        text = FindProblem(game);
        if (text.empty()) {
            Remember(game);
            return game / "eboot.bin";
        }
    }
    return std::nullopt;
}

} // namespace Port
