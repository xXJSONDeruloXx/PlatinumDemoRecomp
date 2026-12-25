// SPDX-License-Identifier: GPL-2.0-or-later

#version 460
#extension GL_EXT_samplerless_texture_functions : require

layout(set = 0, binding = 0) uniform texture2D color_in;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

void main() {
    color = vec4(texelFetch(color_in, ivec2(gl_FragCoord.xy), 0).rgb, 1.0);
}
