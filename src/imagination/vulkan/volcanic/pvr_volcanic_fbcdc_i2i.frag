/*
 * Copyright © 2026 Freesilicon Contributors
 * SPDX-License-Identifier: MIT
 *
 * Fragment shader for GPU FBCDC image-to-image copies.
 */
#version 450

layout(set = 0, binding = 0) uniform sampler2D srcTex;

layout(push_constant) uniform PC {
   vec4 dst_ndc;
   vec4 src_uv; /* xy = offset, zw = size of a texel */
} pc;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

void main()
{
   /* A texelFetch would convert the coordinates to integers and back. */
   outColor = textureLod(srcTex, gl_FragCoord.xy * pc.src_uv.zw + pc.src_uv.xy, 0.0);
}
