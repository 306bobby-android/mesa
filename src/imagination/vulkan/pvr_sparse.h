/*
 * Copyright © 2027 306bobby-android
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PVR_SPARSE_H
#define PVR_SPARSE_H

#include <stdbool.h>

#include <vulkan/vulkan_core.h>

struct pvr_buffer;
struct pvr_device;
struct pvr_image;
struct pvr_physical_device;
struct vk_queue_submit;

bool pvr_sparse_image_supported(const struct pvr_physical_device *pdevice,
                                const VkPhysicalDeviceImageFormatInfo2 *info);

VkResult pvr_sparse_buffer_init(struct pvr_device *device,
                                struct pvr_buffer *buffer);
VkResult pvr_sparse_image_init(struct pvr_device *device,
                               struct pvr_image *image);

VkResult pvr_sparse_submit_binds(struct pvr_device *device,
                                 const struct vk_queue_submit *submit);

#endif /* PVR_SPARSE_H */
