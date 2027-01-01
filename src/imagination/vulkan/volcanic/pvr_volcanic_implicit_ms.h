/*
 * Copyright © 2026 Omamobile Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PVR_VOLCANIC_IMPLICIT_MS_H
#define PVR_VOLCANIC_IMPLICIT_MS_H

#include <vulkan/vulkan_core.h>

struct pvr_device;
struct pvr_image;
struct pvr_image_view;

/* The image that takes the place of a single sampled attachment in
 * VK_EXT_multisampled_render_to_single_sampled renders, or of a YCbCr one in
 * VK_ANDROID_external_format_resolve renders. NULL if out of memory.
 */
const struct pvr_image_view *
pvr_volcanic_implicit_ms_view(struct pvr_device *device,
                              const struct pvr_image_view *view,
                              VkSampleCountFlagBits samples);

void pvr_volcanic_implicit_ms_finish(struct pvr_device *device,
                                     struct pvr_image *image);

#endif /* PVR_VOLCANIC_IMPLICIT_MS_H */
