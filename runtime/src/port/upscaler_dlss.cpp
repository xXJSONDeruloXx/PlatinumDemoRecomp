// SPDX-License-Identifier: GPL-2.0-or-later

// Before anything else that includes Vulkan, which it configures.
#include "video_core/renderer_vulkan/vk_common.h"

#include "common/logging/log.h"
#include "common/path_util.h"
#include "dlss_bridge/dlss_bridge.h"
#include "port/dlss_files.h"
#include "port/library.h"
#include "port/upscaler.h"
#include "video_core/renderer_vulkan/vk_instance.h"

namespace Port {

namespace {

DlssBridgeImage Image(const UpscalerImage& image) {
    return {
        .image = image.image,
        .view = image.view,
        .format = static_cast<VkFormat>(image.format),
        .width = image.size.width,
        .height = image.size.height,
    };
}

void Log(const char* message) {
    std::string text{message};
    std::erase_if(text, [](char c) { return c < ' '; });
    LOG_INFO(Render_Vulkan, "{}", text);
}

std::atomic_bool is_missing{};
std::atomic_bool is_reconstruction_missing{};
std::atomic_bool has_reconstruction{};

class Dlss final : public UpscalerBackend {
public:
    explicit Dlss(Library library_) : library{std::move(library_)} {
        version = library.Get<PFN_DlssBridgeVersion>("DlssBridgeVersion");
        start = library.Get<PFN_DlssBridgeStart>("DlssBridgeStart");
        can_reconstruct = library.Get<PFN_DlssBridgeCanReconstruct>("DlssBridgeCanReconstruct");
        resize = library.Get<PFN_DlssBridgeResize>("DlssBridgeResize");
        evaluate = library.Get<PFN_DlssBridgeEvaluate>("DlssBridgeEvaluate");
        stop = library.Get<PFN_DlssBridgeStop>("DlssBridgeStop");
    }

    ~Dlss() override {
        is_reconstruction_missing = false;
        has_reconstruction = false;
        if (started) {
            stop();
        }
    }

    bool Start(const Vulkan::Instance& instance, const std::filesystem::path& folder) {
        if (!version || !start || !can_reconstruct || !resize || !evaluate || !stop ||
            version() != DLSS_BRIDGE_VERSION) {
            LOG_ERROR(Render_Vulkan, "dlss_bridge.dll belongs to another version");
            return false;
        }
        const auto logs = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        const auto library_folder = folder.wstring();
        const auto data_folder = logs.wstring();
        const auto other_folder = DlssFiles::Find(DlssFiles::Library::RayReconstruction);
        const auto reconstruction_folder = other_folder ? other_folder->wstring() : std::wstring{};
        const DlssBridgeDevice device{
            .instance = instance.GetInstance(),
            .physical_device = instance.GetPhysicalDevice(),
            .device = instance.GetDevice(),
            .get_instance_proc_addr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr,
            .get_device_proc_addr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr,
            .library_folder = library_folder.c_str(),
            .reconstruction_folder = other_folder ? reconstruction_folder.c_str() : nullptr,
            .data_folder = data_folder.c_str(),
            .log = Log,
        };
        const u32 error = start(&device);
        if (error) {
            LOG_WARNING(Render_Vulkan, "DLSS is not available, error {:#x}", error);
        }
        started = error == 0;
        if (started && other_folder) {
            const u32 reason = can_reconstruct();
            has_reconstruction = reason == 0;
            LOG_INFO(Render_Vulkan, "Ray Reconstruction: {:#x}", reason);
        }
        is_reconstruction_missing = started && !other_folder;
        return started;
    }

    bool CanReconstruct() const override {
        return has_reconstruction;
    }

    bool Resize(vk::CommandBuffer cmdbuf, vk::Extent2D render, vk::Extent2D output,
                Light light) override {
        const u32 error =
            resize(cmdbuf, render.width, render.height, output.width, output.height,
                   light == Light::Noisy        ? DlssBridgeNoisy
                   : light == Light::Flickering ? DlssBridgeFlickering
                                                : DlssBridgeCalm);
        if (error) {
            LOG_ERROR(Render_Vulkan, "DLSS cannot start, error {:#x}", error);
        }
        return error == 0;
    }

    bool Evaluate(vk::CommandBuffer cmdbuf, const UpscalerFrame& frame) override {
        DlssBridgeGuides guides;
        if (frame.guides) {
            guides = {
                .diffuse_albedo = Image(frame.guides->diffuse_albedo),
                .specular_albedo = Image(frame.guides->specular_albedo),
                .normal_roughness = Image(frame.guides->normal_roughness),
            };
        }
        const DlssBridgeFrame values{
            .color = Image(frame.color),
            .depth = Image(frame.depth),
            .motion = Image(frame.motion),
            .output = Image(frame.output),
            .render_width = frame.render_size.width,
            .render_height = frame.render_size.height,
            .jitter_x = frame.jitter[0],
            .jitter_y = frame.jitter[1],
            .milliseconds = frame.seconds * 1000.0f,
            .reset = frame.reset,
            .guides = frame.guides ? &guides : nullptr,
        };
        const u32 error = evaluate(cmdbuf, &values);
        if (error && error != last_error) {
            LOG_ERROR(Render_Vulkan, "DLSS failed, error {:#x}", error);
        }
        last_error = error;
        return error == 0;
    }

private:
    Library library;
    PFN_DlssBridgeVersion version{};
    PFN_DlssBridgeStart start{};
    PFN_DlssBridgeCanReconstruct can_reconstruct{};
    PFN_DlssBridgeResize resize{};
    PFN_DlssBridgeEvaluate evaluate{};
    PFN_DlssBridgeStop stop{};
    bool started{};
    u32 last_error{};
};

} // namespace

bool IsDlssMissing() {
    return is_missing;
}

bool IsReconstructionMissing() {
    return is_reconstruction_missing;
}

bool HasReconstruction() {
    return has_reconstruction;
}

std::span<const char* const> DlssDeviceExtensions() {
    static constexpr std::array names{"VK_NVX_binary_import", "VK_NVX_image_view_handle"};
    return names;
}

std::unique_ptr<UpscalerBackend> CreateDlss(const Vulkan::Instance& instance) {
    if (instance.GetDriverID() != vk::DriverId::eNvidiaProprietary) {
        return nullptr;
    }
    Library library{"dlss_bridge.dll"};
    if (!library) {
        LOG_INFO(Render_Vulkan, "DLSS is missing: there is no dlss_bridge.dll");
        return nullptr;
    }
    const auto folder = DlssFiles::Find(DlssFiles::Library::SuperResolution);
    is_missing = !folder;
    if (!folder) {
        LOG_INFO(Render_Vulkan, "DLSS is missing: there is no nvngx_dlss.dll");
        return nullptr;
    }
    auto dlss = std::make_unique<Dlss>(std::move(library));
    return dlss->Start(instance, *folder) ? std::move(dlss) : nullptr;
}

} // namespace Port
