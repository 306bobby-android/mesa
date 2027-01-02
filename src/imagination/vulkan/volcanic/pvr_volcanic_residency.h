/*
 * Copyright © 2027 306bobby-android
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PVR_VOLCANIC_RESIDENCY_H
#define PVR_VOLCANIC_RESIDENCY_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

#include "pvr_common.h"

struct pvr_buffer;
struct pvr_device;
struct pvr_image;
struct pvr_volcanic_tex_image_info;

void pvr_volcanic_residency_init(struct pvr_device *device);
void pvr_volcanic_residency_finish(struct pvr_device *device);

void pvr_volcanic_compose_tex_swizzle(VkFormat vk_format,
                                             const VkComponentMapping *mapping,
                                             uint8_t swiz_out[static 4]);

/* Changes the description of a view to one that reads the residency. */
bool pvr_volcanic_residency_view(const struct pvr_image *image,
                                 VkFormat format,
                                 struct pvr_volcanic_tex_image_info *info);

VkResult pvr_volcanic_residency_add(struct pvr_device *device,
                                    const struct pvr_image_descriptor *state,
                                    const uint64_t words[static 4]);
void pvr_volcanic_residency_remove(struct pvr_device *device,
                                   const struct pvr_image_descriptor *state);

void pvr_volcanic_residency_add_buffer(struct pvr_device *device,
                                       struct pvr_buffer *buffer);
void pvr_volcanic_residency_remove_buffer(struct pvr_device *device,
                                          struct pvr_buffer *buffer);

/* Both take a texture state the way the TPU gets it. */
void pvr_volcanic_residency_link(struct pvr_device *device, void *tpu_state);
void pvr_volcanic_residency_link_buffer(struct pvr_device *device,
                                        const struct pvr_image_descriptor *shader_state,
                                        bool uniform,
                                        uint64_t words[static 4]);

#endif /* PVR_VOLCANIC_RESIDENCY_H */
