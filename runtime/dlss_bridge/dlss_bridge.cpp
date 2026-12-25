// SPDX-License-Identifier: MIT

#include "dlss_bridge.h"

#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_vk.h>

#define EXPORT extern "C" __declspec(dllexport)

namespace {

// Any UUID will do for a project without an application id from NVIDIA.
constexpr char ProjectId[] = "3b2f0d5e-7c1a-4f0e-9a54-6d1f8e2c9b70";
constexpr VkImageSubresourceRange WholeImage{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

VkDevice device{};
NVSDK_NGX_Parameter* parameters{};
NVSDK_NGX_Handle* feature{};
void (*write_log)(const char*){};

void NVSDK_CONV Log(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
    if (write_log) {
        write_log(message);
    }
}

uint32_t Status(NVSDK_NGX_Result result) {
    return NVSDK_NGX_SUCCEED(result) ? 0 : static_cast<uint32_t>(result);
}

void Release() {
    if (feature) {
        NVSDK_NGX_VULKAN_ReleaseFeature(feature);
        feature = nullptr;
    }
}

NVSDK_NGX_Resource_VK Resource(const DlssBridgeImage& image, bool write) {
    return NVSDK_NGX_Create_ImageView_Resource_VK(image.view, image.image, WholeImage, image.format,
                                                  image.width, image.height, write);
}

NVSDK_NGX_PerfQuality_Value Quality(uint32_t render_height, uint32_t output_height) {
    const float ratio = static_cast<float>(render_height) / static_cast<float>(output_height);
    if (ratio > 0.9f) {
        return NVSDK_NGX_PerfQuality_Value_DLAA;
    }
    if (ratio > 0.62f) {
        return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    }
    if (ratio > 0.54f) {
        return NVSDK_NGX_PerfQuality_Value_Balanced;
    }
    if (ratio > 0.42f) {
        return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    }
    return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}

} // namespace

EXPORT uint32_t DlssBridgeVersion() {
    return DLSS_BRIDGE_VERSION;
}

EXPORT void DlssBridgeStop() {
    Release();
    if (parameters) {
        NVSDK_NGX_VULKAN_DestroyParameters(parameters);
        parameters = nullptr;
    }
    if (device) {
        NVSDK_NGX_VULKAN_Shutdown1(device);
        device = nullptr;
    }
}

EXPORT uint32_t DlssBridgeStart(const DlssBridgeDevice* info) {
    NVSDK_NGX_FeatureCommonInfo common{};
    common.PathListInfo.Path = &info->library_folder;
    common.PathListInfo.Length = 1;
    write_log = info->log;
    common.LoggingInfo.LoggingCallback = Log;
    common.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
    common.LoggingInfo.DisableOtherLoggingSinks = true;
    auto result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        ProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", info->data_folder, info->instance,
        info->physical_device, info->device, info->get_instance_proc_addr,
        info->get_device_proc_addr, &common);
    if (NVSDK_NGX_FAILED(result)) {
        return Status(result);
    }
    device = info->device;
    result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&parameters);
    if (NVSDK_NGX_FAILED(result)) {
        parameters = nullptr;
        DlssBridgeStop();
        return Status(result);
    }
    int available = 0;
    parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    if (!available) {
        int reason = 0;
        parameters->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &reason);
        DlssBridgeStop();
        return reason ? static_cast<uint32_t>(reason)
                      : static_cast<uint32_t>(NVSDK_NGX_Result_FAIL_FeatureNotSupported);
    }
    return 0;
}

EXPORT uint32_t DlssBridgeResize(VkCommandBuffer commands, uint32_t render_width,
                                 uint32_t render_height, uint32_t output_width,
                                 uint32_t output_height) {
    Release();
    NVSDK_NGX_DLSS_Create_Params create{};
    create.Feature.InWidth = render_width;
    create.Feature.InHeight = render_height;
    create.Feature.InTargetWidth = output_width;
    create.Feature.InTargetHeight = output_height;
    create.Feature.InPerfQualityValue = Quality(render_height, output_height);
    create.InEnableOutputSubrects = true;
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    return Status(
        NGX_VULKAN_CREATE_DLSS_EXT1(device, commands, 1, 1, &feature, parameters, &create));
}

EXPORT uint32_t DlssBridgeEvaluate(VkCommandBuffer commands, const DlssBridgeFrame* frame) {
    auto color = Resource(frame->color, false);
    auto depth = Resource(frame->depth, false);
    auto motion = Resource(frame->motion, false);
    auto output = Resource(frame->output, true);
    NVSDK_NGX_VK_DLSS_Eval_Params evaluate{};
    evaluate.Feature.pInColor = &color;
    evaluate.Feature.pInOutput = &output;
    evaluate.pInDepth = &depth;
    evaluate.pInMotionVectors = &motion;
    evaluate.InJitterOffsetX = frame->jitter_x;
    evaluate.InJitterOffsetY = frame->jitter_y;
    evaluate.InRenderSubrectDimensions = {frame->render_width, frame->render_height};
    evaluate.InReset = frame->reset;
    evaluate.InMVScaleX = 1.0f;
    evaluate.InMVScaleY = 1.0f;
    evaluate.InPreExposure = 1.0f;
    evaluate.InExposureScale = 1.0f;
    evaluate.InFrameTimeDeltaInMsec = frame->milliseconds;
    return Status(NGX_VULKAN_EVALUATE_DLSS_EXT(commands, feature, parameters, &evaluate));
}
