// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <optional>

/// NVIDIA's license doesn't let this project hand out the libraries behind DLSS, so the player gets
/// them from NVIDIA.
namespace Port::DlssFiles {

constexpr const char* LicenseUrl = "https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt";

enum class Library {
    SuperResolution,   ///< nvngx_dlss.dll
    RayReconstruction, ///< nvngx_dlssd.dll
};

enum class State {
    Idle,
    Downloading,
    Done,
    Failed,
};

/// Uses this file, which a launcher has downloaded.
void Use(const std::filesystem::path& file);

/// The folder that holds a library, or nothing.
std::optional<std::filesystem::path> Find(Library library);

/// How many bytes those that aren't there have.
std::size_t MissingSize();

/// Downloads them in the background. Only after the player has accepted NVIDIA's license.
void Download();

State GetState();
/// 0 to 1.
float Progress();
/// Why it failed.
const char* Problem();

/// Goes up when the libraries have arrived.
int Version();

/// Downloads them for a launcher's setup step, which reads the progress that is printed.
int DownloadAndReport();

} // namespace Port::DlssFiles
