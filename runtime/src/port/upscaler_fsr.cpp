// SPDX-License-Identifier: GPL-2.0-or-later

// Before anything else that includes Vulkan, which it configures.
#include "video_core/renderer_vulkan/vk_common.h"

#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "port/library.h"
#include "port/settings.h"
#include "port/upscaler.h"
#include "video_core/renderer_vulkan/vk_instance.h"

namespace Port {

namespace {

void Message(uint32_t type, const wchar_t* message) {
    std::string text;
    for (; *message; ++message) {
        text += static_cast<char>(*message);
    }
    LOG_WARNING(Render_Vulkan, "FSR: {}", text);
}

/// FSR asks for functions by the names they had as extensions, which drivers only know while those
/// extensions are enabled. The functions themselves are part of Vulkan 1.1 and later.
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name) {
    const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
    if (const auto function = get(device, name)) {
        return function;
    }
    std::string core{name};
    if (core.ends_with("KHR")) {
        core.resize(core.size() - 3);
        return get(device, core.c_str());
    }
    return nullptr;
}

FfxApiResource Resource(const UpscalerImage& image, uint32_t state) {
    const bool is_output = state == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS;
    FfxApiResource resource{};
    resource.resource = reinterpret_cast<void*>(static_cast<VkImage>(image.image));
    resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    resource.description.format = ffxApiGetSurfaceFormatVK(static_cast<VkFormat>(image.format));
    resource.description.width = image.size.width;
    resource.description.height = image.size.height;
    resource.description.depth = 1;
    resource.description.mipCount = 1;
    resource.description.usage =
        is_output ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
    resource.state = state;
    return resource;
}

class Fsr final : public UpscalerBackend {
public:
    Fsr(const Vulkan::Instance& instance_, Library library_)
        : instance{instance_}, library{std::move(library_)} {
        create = library.Get<PfnFfxCreateContext>("ffxCreateContext");
        destroy = library.Get<PfnFfxDestroyContext>("ffxDestroyContext");
        dispatch = library.Get<PfnFfxDispatch>("ffxDispatch");
    }

    ~Fsr() override {
        Release();
    }

    bool IsComplete() const {
        return create && destroy && dispatch;
    }

    bool Resize(vk::CommandBuffer, vk::Extent2D render, vk::Extent2D output, Light) override {
        Release();
        ffxCreateBackendVKDesc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.vkDevice = instance.GetDevice();
        backend.vkPhysicalDevice = instance.GetPhysicalDevice();
        backend.vkDeviceProcAddr = GetDeviceProcAddr;
        ffxCreateContextDescUpscale upscale{};
        upscale.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        upscale.header.pNext = &backend.header;
        upscale.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
        upscale.maxRenderSize = {render.width, render.height};
        upscale.maxUpscaleSize = {output.width, output.height};
        upscale.fpMessage = Message;
        const auto result = create(&context, &upscale.header, nullptr);
        if (result != FFX_API_RETURN_OK) {
            LOG_ERROR(Render_Vulkan, "FSR cannot start, error {}", result);
            context = nullptr;
        }
        return context != nullptr;
    }

    bool Evaluate(vk::CommandBuffer cmdbuf, const UpscalerFrame& frame) override {
        ffxDispatchDescUpscale desc{};
        desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        desc.commandList = static_cast<VkCommandBuffer>(cmdbuf);
        desc.color = Resource(frame.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        desc.depth = Resource(frame.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        desc.motionVectors = Resource(frame.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        desc.output = Resource(frame.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        desc.jitterOffset = {frame.jitter[0], frame.jitter[1]};
        desc.motionVectorScale = {1.0f, 1.0f};
        desc.renderSize = {frame.render_size.width, frame.render_size.height};
        desc.upscaleSize = {frame.output_size.width, frame.output_size.height};
        desc.frameTimeDelta = frame.seconds * 1000.0f;
        desc.preExposure = 1.0f;
        desc.reset = frame.reset;
        desc.cameraNear = frame.near_plane;
        desc.cameraFar = frame.far_plane;
        // The game does not tell its field of view here. It only sets how fast FSR takes parts of
        // the picture for newly visible, so the usual one of the game is close enough.
        desc.cameraFovAngleVertical = 0.75f;
        desc.viewSpaceToMetersFactor = 1.0f;
        desc.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
        return dispatch(&context, &desc.header) == FFX_API_RETURN_OK;
    }

private:
    void Release() {
        if (context) {
            destroy(&context, nullptr);
            context = nullptr;
        }
    }

    const Vulkan::Instance& instance;
    Library library;
    PfnFfxCreateContext create{};
    PfnFfxDestroyContext destroy{};
    PfnFfxDispatch dispatch{};
    ffxContext context{};
};

} // namespace

std::unique_ptr<UpscalerBackend> CreateFsr(const Vulkan::Instance& instance) {
    Library library{"amd_fidelityfx_vk.dll"};
    if (!library) {
        LOG_WARNING(Render_Vulkan, "FSR is missing: there is no amd_fidelityfx_vk.dll");
        return nullptr;
    }
    auto fsr = std::make_unique<Fsr>(instance, std::move(library));
    return fsr->IsComplete() ? std::move(fsr) : nullptr;
}

} // namespace Port
