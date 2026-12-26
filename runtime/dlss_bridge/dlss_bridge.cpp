// SPDX-License-Identifier: MIT

#include "dlss_bridge.h"

#include <initializer_list>

#include <nvsdk_ngx_helpers_vk.h>
// Needs the one above.
#include <nvsdk_ngx_helpers_dlssd_vk.h>
#include <nvsdk_ngx_vk.h>

#define EXPORT extern "C" __declspec(dllexport)

namespace {

// Any UUID will do for a project without an application id from NVIDIA.
constexpr char ProjectId[] = "3b2f0d5e-7c1a-4f0e-9a54-6d1f8e2c9b70";
constexpr VkImageSubresourceRange WholeImage{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

VkDevice device{};
NVSDK_NGX_Parameter* parameters{};
NVSDK_NGX_Handle* feature{};
NVSDK_NGX_Handle* reconstruction{};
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
    for (auto* handle : {&feature, &reconstruction}) {
        if (*handle) {
            NVSDK_NGX_VULKAN_ReleaseFeature(*handle);
            *handle = nullptr;
        }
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
    const wchar_t* const folders[]{info->library_folder, info->reconstruction_folder};
    common.PathListInfo.Path = folders;
    common.PathListInfo.Length = info->reconstruction_folder ? 2 : 1;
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

EXPORT uint32_t DlssBridgeCanReconstruct() {
    int available = 0;
    if (parameters) {
        parameters->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
    }
    if (available) {
        return 0;
    }
    int reason = 0;
    if (parameters) {
        parameters->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &reason);
    }
    return reason ? static_cast<uint32_t>(reason)
                  : static_cast<uint32_t>(NVSDK_NGX_Result_FAIL_FeatureNotSupported);
}

EXPORT uint32_t DlssBridgeResize(VkCommandBuffer commands, uint32_t render_width,
                                 uint32_t render_height, uint32_t output_width,
                                 uint32_t output_height, int light) {
    Release();
    NVSDK_NGX_DLSS_Create_Params create{};
    create.Feature.InWidth = render_width;
    create.Feature.InHeight = render_height;
    create.Feature.InTargetWidth = output_width;
    create.Feature.InTargetHeight = output_height;
    create.Feature.InPerfQualityValue = Quality(render_height, output_height);
    create.InEnableOutputSubrects = true;
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    // The usual network for these scales draws a grid of dots where the light flickers. The one that
    // DLSS takes for lower scales doesn't, but it is slower on older cards.
    const auto network = light == DlssBridgeFlickering ? NVSDK_NGX_DLSS_Hint_Render_Preset_M
                                                       : NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
    for (const char* mode : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
                             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced}) {
        parameters->Set(mode, static_cast<uint32_t>(network));
    }
    const auto result =
        NGX_VULKAN_CREATE_DLSS_EXT1(device, commands, 1, 1, &feature, parameters, &create);
    if (light != DlssBridgeNoisy || NVSDK_NGX_FAILED(result)) {
        return Status(result);
    }
    NVSDK_NGX_DLSSD_Create_Params other{};
    other.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
    other.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;
    other.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_HW;
    other.InWidth = render_width;
    other.InHeight = render_height;
    other.InTargetWidth = output_width;
    other.InTargetHeight = output_height;
    other.InPerfQualityValue = create.Feature.InPerfQualityValue;
    other.InFeatureCreateFlags =
        NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
    other.InEnableOutputSubrects = true;
    return Status(NGX_VULKAN_CREATE_DLSSD_EXT1(device, commands, 1, 1, &reconstruction, parameters,
                                               &other));
}

EXPORT uint32_t DlssBridgeEvaluate(VkCommandBuffer commands, const DlssBridgeFrame* frame) {
    auto color = Resource(frame->color, false);
    auto depth = Resource(frame->depth, false);
    auto motion = Resource(frame->motion, false);
    auto output = Resource(frame->output, true);
    if (frame->guides && reconstruction) {
        auto diffuse = Resource(frame->guides->diffuse_albedo, false);
        auto specular = Resource(frame->guides->specular_albedo, false);
        auto normal = Resource(frame->guides->normal_roughness, false);
        NVSDK_NGX_VK_DLSSD_Eval_Params evaluate{};
        evaluate.pInDiffuseAlbedo = &diffuse;
        evaluate.pInSpecularAlbedo = &specular;
        evaluate.pInNormals = &normal;
        evaluate.pInRoughness = &normal;
        evaluate.pInColor = &color;
        evaluate.pInOutput = &output;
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
        return Status(
            NGX_VULKAN_EVALUATE_DLSSD_EXT(commands, reconstruction, parameters, &evaluate));
    }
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
