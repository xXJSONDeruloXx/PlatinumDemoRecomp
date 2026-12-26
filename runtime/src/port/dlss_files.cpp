// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>

#ifdef _WIN32
#include <windows.h>

#include <bcrypt.h>
#include <winhttp.h>
#endif

#include "common/logging/log.h"
#include "common/path_util.h"
#include "port/dlss_files.h"

namespace Port::DlssFiles {

namespace {

namespace fs = std::filesystem;

struct Source {
    const char* name;
    std::size_t size;
    std::array<std::uint8_t, 32> sha256;
};
constexpr std::array<Source, 2> Sources{{
    {"nvngx_dlss.dll", 58956912, {0xd0, 0x0b, 0x5b, 0x0a, 0xb2, 0x9c, 0x3c, 0xa1, 0x01, 0xb7, 0x0c,
                                  0x3a, 0x5e, 0xcb, 0x3a, 0x01, 0xb7, 0xef, 0x33, 0x76, 0x6a, 0x33,
                                  0x83, 0xa2, 0x8a, 0x18, 0x62, 0x30, 0x83, 0xe6, 0x12, 0x3e}},
    {"nvngx_dlssd.dll", 48343664, {0xb4, 0x94, 0x35, 0xae, 0x34, 0x6f, 0x22, 0x7f, 0xea, 0xfe, 0x7b,
                                   0xbe, 0x93, 0x7d, 0x88, 0x27, 0x7e, 0xa0, 0xee, 0x73, 0x23, 0x97,
                                   0x5e, 0xc0, 0x64, 0x88, 0xf3, 0x77, 0xfd, 0xb4, 0x6c, 0xee}},
}};
constexpr const char* FileName = Sources[0].name;
constexpr const char* GivenFile = "PLATINUM_DEMO_DLSS"; ///< Survives a restart of the game.

std::atomic<State> state{};
std::atomic<float> progress{};
std::atomic<const char*> problem{""};
std::atomic<int> version{};

fs::path ProgramFolder() {
    const char* const base = SDL_GetBasePath();
    return base ? fs::path{reinterpret_cast<const char8_t*>(base)} : fs::path{};
}

fs::path GivenFolder() {
    const char* const file = SDL_getenv_unsafe(GivenFile);
    return file ? fs::path{reinterpret_cast<const char8_t*>(file)}.parent_path() : fs::path{};
}

fs::path UserFolder() {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "ngx";
}

#ifdef _WIN32

constexpr const wchar_t* Host = L"raw.githubusercontent.com";
constexpr const wchar_t* Path = L"/NVIDIA/DLSS/v310.9.16/lib/Windows_x86_64/rel/";

struct CloseInternet {
    void operator()(void* handle) const {
        WinHttpCloseHandle(handle);
    }
};
using Internet = std::unique_ptr<void, CloseInternet>;

/// Returns what went wrong, or nothing. The progress goes on from what is done already.
const char* Fetch(const Source& source, std::vector<std::uint8_t>& data, std::size_t done,
                  std::size_t all) {
    const std::wstring path = Path + fs::path{source.name}.wstring();
    constexpr const char* no_connection = "No connection to github.com.";
    const Internet session{WinHttpOpen(L"PlatinumDemoRecomp", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session) {
        return no_connection;
    }
    const Internet connection{WinHttpConnect(session.get(), Host, INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection) {
        return no_connection;
    }
    const Internet request{WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE)};
    if (!request ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        return no_connection;
    }
    DWORD status = 0;
    DWORD length = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &length,
                             WINHTTP_NO_HEADER_INDEX) ||
        status != HTTP_STATUS_OK) {
        return "The file is no longer in its place on github.com.";
    }
    data.resize(source.size);
    std::size_t have = 0;
    while (have < source.size) {
        DWORD part = 0;
        const auto most = static_cast<DWORD>(std::min<std::size_t>(source.size - have, 1 << 18));
        if (!WinHttpReadData(request.get(), data.data() + have, most, &part) || part == 0) {
            return "The connection was lost.";
        }
        have += part;
        progress = static_cast<float>(done + have) / static_cast<float>(all);
    }
    return nullptr;
}

bool IsGenuine(const Source& source, std::vector<std::uint8_t>& data) {
    std::array<std::uint8_t, 32> hash{};
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, data.data(),
                      static_cast<ULONG>(data.size()), hash.data(),
                      static_cast<ULONG>(hash.size())) == 0 &&
           hash == source.sha256;
}

#else

const char* Fetch(const Source&, std::vector<std::uint8_t>&, std::size_t, std::size_t) {
    return "DLSS is only supported on Windows.";
}

bool IsGenuine(const Source&, std::vector<std::uint8_t>&) {
    return false;
}

#endif

bool Save(const Source& source, const std::vector<std::uint8_t>& data, const fs::path& folder) {
    std::error_code error;
    fs::create_directories(folder, error);
    const fs::path unfinished = folder / "nvngx_dlss.part";
    {
        std::ofstream file{unfinished, std::ios::binary};
        file.write(reinterpret_cast<const char*>(data.data()),
                   static_cast<std::streamsize>(data.size()));
        if (!file.flush()) {
            return false;
        }
    }
    fs::rename(unfinished, folder / source.name, error);
    return !error;
}

std::optional<fs::path> FindFile(const char* name) {
    std::error_code error;
    for (const auto& folder :
         {GivenFolder(), ProgramFolder(), ProgramFolder() / "ngx", UserFolder()}) {
        if (!folder.empty() && fs::is_regular_file(folder / name, error)) {
            return folder;
        }
    }
    return std::nullopt;
}

void Run() {
    const std::size_t all = std::max<std::size_t>(MissingSize(), 1);
    std::size_t done = 0;
    for (const Source& source : Sources) {
        if (FindFile(source.name)) {
            continue;
        }
        std::vector<std::uint8_t> data;
        const char* error = Fetch(source, data, done, all);
        if (!error && !IsGenuine(source, data)) {
            error = "The download was damaged.";
        }
        // The folder of the program goes along when the player moves it, but can be
        // write-protected.
        if (!error && !Save(source, data, ProgramFolder() / "ngx") &&
            !Save(source, data, UserFolder())) {
            error = "The file could not be saved.";
        }
        if (error) {
            LOG_ERROR(Render, "{} was not downloaded: {}", source.name, error);
            problem = error;
            // What did arrive can be used.
            version += done != 0;
            state = State::Failed;
            return;
        }
        done += source.size;
        LOG_INFO(Render, "{} was downloaded", source.name);
    }
    ++version;
    state = State::Done;
}

} // namespace

void Use(const fs::path& file) {
    if (file.filename() != FileName) {
        // NVIDIA's code looks for the library by its name.
        std::error_code error;
        fs::create_directories(UserFolder(), error);
        fs::copy_file(file, UserFolder() / FileName, fs::copy_options::update_existing, error);
        return;
    }
    SDL_setenv_unsafe(GivenFile, Common::FS::PathToUTF8String(file).c_str(), 1);
}

std::optional<fs::path> Find(Library library) {
    return FindFile(Sources[static_cast<std::size_t>(library)].name);
}

std::size_t MissingSize() {
    std::size_t size = 0;
    for (const Source& source : Sources) {
        size += FindFile(source.name) ? 0 : source.size;
    }
    return size;
}

void Download() {
    if (state.exchange(State::Downloading) == State::Downloading) {
        return;
    }
    progress = 0;
    std::thread{Run}.detach();
}

State GetState() {
    return state;
}

float Progress() {
    return progress;
}

const char* Problem() {
    return problem;
}

int Version() {
    return version;
}

int DownloadAndReport() {
    if (MissingSize() == 0) {
        std::puts("progress 1 DLSS is already there");
        return 0;
    }
    Download();
    while (state == State::Downloading) {
        std::printf("progress %.2f Downloading DLSS from NVIDIA\n", progress.load());
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds{500});
    }
    if (state == State::Failed) {
        std::puts(problem);
        return 1;
    }
    std::puts("progress 1 DLSS is ready");
    return 0;
}

} // namespace Port::DlssFiles
