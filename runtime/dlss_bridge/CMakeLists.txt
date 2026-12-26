# SPDX-License-Identifier: MIT

# The DLSS SDK is licensed by NVIDIA and is not part of this repository. Without it the port is
# built without DLSS. tools/fetch_upscalers.py fetches it.
set(DLSS_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../deps/dlss" CACHE PATH
    "Checkout of https://github.com/NVIDIA/DLSS")

if (NOT WIN32 OR NOT EXISTS "${DLSS_SDK}/include/nvsdk_ngx_vk.h")
    message(STATUS "There is no DLSS SDK: building without DLSS")
    return()
endif()

add_library(dlss_bridge SHARED dlss_bridge.cpp dlss_bridge.h)
target_compile_features(dlss_bridge PRIVATE cxx_std_20)
set_property(TARGET dlss_bridge PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
target_include_directories(dlss_bridge PRIVATE "${DLSS_SDK}/include")
target_link_libraries(dlss_bridge PRIVATE Vulkan::Headers
                      "${DLSS_SDK}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib" advapi32 user32)
set_target_properties(dlss_bridge PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_custom_command(TARGET dlss_bridge POST_BUILD
                   COMMAND ${CMAKE_COMMAND} -E copy_if_different
                           "${DLSS_SDK}/lib/Windows_x86_64/rel/nvngx_dlss.dll"
                           "${DLSS_SDK}/lib/Windows_x86_64/rel/nvngx_dlssd.dll"
                           "$<TARGET_FILE_DIR:dlss_bridge>")
