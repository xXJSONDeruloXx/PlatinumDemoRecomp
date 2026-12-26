/* SPDX-License-Identifier: MIT */

/* A C interface to DLSS Super Resolution and Ray Reconstruction on Vulkan. The bridge is a library of its own, so that the
 * game port neither contains nor needs any code of NVIDIA. */

#pragma once

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DLSS_BRIDGE_VERSION 3

typedef struct DlssBridgeDevice {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
    PFN_vkGetDeviceProcAddr get_device_proc_addr;
    const wchar_t* library_folder; /* Where nvngx_dlss.dll is. */
    const wchar_t* reconstruction_folder; /* Where nvngx_dlssd.dll is, or null. */
    const wchar_t* data_folder;    /* Where DLSS may write files. */
    void (*log)(const char* message);
} DlssBridgeDevice;

typedef struct DlssBridgeImage {
    VkImage image;
    VkImageView view;
    VkFormat format;
    uint32_t width;
    uint32_t height;
} DlssBridgeImage;

/* What Ray Reconstruction knows of the surfaces. The images are like the other inputs. */
typedef struct DlssBridgeGuides {
    DlssBridgeImage diffuse_albedo;
    DlssBridgeImage specular_albedo;
    DlssBridgeImage normal_roughness; /* Roughness is in alpha. */
} DlssBridgeGuides;

/* Images may be larger than what is used of them, which starts at the top left. DLSS keeps handles
 * to their views, so views may not be destroyed before DlssBridgeStop. */
typedef struct DlssBridgeFrame {
    DlssBridgeImage color; /* The inputs are in the shader read only layout. */
    DlssBridgeImage depth;
    DlssBridgeImage motion; /* In pixels of the inputs, from this frame to the previous one. */
    DlssBridgeImage output; /* In the general layout. */
    uint32_t render_width;
    uint32_t render_height;
    float jitter_x;
    float jitter_y;
    float milliseconds;
    int reset;
    /* With these, Ray Reconstruction takes the place of Super Resolution. Its color has no upper
     * limit and is linear. */
    const DlssBridgeGuides* guides;
} DlssBridgeFrame;

/* All functions return 0 on success and an NGX error otherwise. */
typedef uint32_t (*PFN_DlssBridgeVersion)(void);
typedef uint32_t (*PFN_DlssBridgeStart)(const DlssBridgeDevice* device);
/* What the light in the picture is like. */
enum {
    DlssBridgeCalm,      /* As the game makes it. */
    DlssBridgeFlickering, /* Traced and filtered, but some noise is left. */
    DlssBridgeNoisy,     /* Not even filtered, for Ray Reconstruction. */
};

/* Whether there is Ray Reconstruction. */
typedef uint32_t (*PFN_DlssBridgeCanReconstruct)(void);
typedef uint32_t (*PFN_DlssBridgeResize)(VkCommandBuffer commands, uint32_t render_width,
                                         uint32_t render_height, uint32_t output_width,
                                         uint32_t output_height, int light);
typedef uint32_t (*PFN_DlssBridgeEvaluate)(VkCommandBuffer commands, const DlssBridgeFrame* frame);
typedef void (*PFN_DlssBridgeStop)(void);

#ifdef __cplusplus
}
#endif
