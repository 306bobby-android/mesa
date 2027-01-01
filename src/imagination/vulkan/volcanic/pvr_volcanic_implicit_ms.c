/*
 * Copyright © 2026 Omamobile Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "pvr_volcanic_implicit_ms.h"

#include "pvr_device.h"
#include "pvr_image.h"
#include "util/bitscan.h"
#include "util/simple_mtx.h"
#include "vk_alloc.h"
#include "vk_android.h"
#include "vk_format.h"

/* Owned by the application's image: a render can be suspended in one command
 * buffer and resumed in another, which has to find the same samples.
 */
struct pvr_volcanic_implicit_ms {
   struct pvr_volcanic_implicit_ms *next;
   VkFormat format;
   VkSampleCountFlagBits samples;
   uint32_t level, layer, layer_count;
   VkImageCreateFlags flags;
   VkImage image;
   VkDeviceMemory memory;
   VkImageView view;
};

static void destroy_implicit_ms(struct pvr_device *device,
                                struct pvr_volcanic_implicit_ms *ms)
{
   const struct vk_device_dispatch_table *disp = &device->vk.dispatch_table;
   VkDevice dev = pvr_device_to_handle(device);

   disp->DestroyImageView(dev, ms->view, NULL);
   disp->DestroyImage(dev, ms->image, NULL);
   disp->FreeMemory(dev, ms->memory, NULL);
   vk_free(&device->vk.alloc, ms);
}

static VkResult init_implicit_ms(struct pvr_device *device,
                                 struct pvr_volcanic_implicit_ms *ms,
                                 VkExtent3D extent)
{
   const struct vk_device_dispatch_table *disp = &device->vk.dispatch_table;
   VkDevice dev = pvr_device_to_handle(device);
   const bool ds = vk_format_is_depth_or_stencil(ms->format);

   const VkImageCreateInfo image_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .flags = ms->flags,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = ms->format,
      .extent = { extent.width, extent.height, 1U },
      .mipLevels = 1U,
      .arrayLayers = ms->layer_count,
      .samples = ms->samples,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = ds ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                  : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   };
   VkResult result = disp->CreateImage(dev, &image_info, NULL, &ms->image);
   if (result != VK_SUCCESS)
      return result;

   const VkImageMemoryRequirementsInfo2 req_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
      .image = ms->image,
   };
   VkMemoryRequirements2 req = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
   };
   disp->GetImageMemoryRequirements2(dev, &req_info, &req);
   const VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.memoryRequirements.size,
      .memoryTypeIndex = ffs(req.memoryRequirements.memoryTypeBits) - 1,
   };
   result = disp->AllocateMemory(dev, &alloc_info, NULL, &ms->memory);
   if (result != VK_SUCCESS)
      return result;

   const VkBindImageMemoryInfo bind_info = {
      .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
      .image = ms->image,
      .memory = ms->memory,
   };
   result = disp->BindImageMemory2(dev, 1U, &bind_info);
   if (result != VK_SUCCESS)
      return result;

   const VkImageViewCreateInfo view_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = ms->image,
      .viewType = ms->layer_count > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                       : VK_IMAGE_VIEW_TYPE_2D,
      .format = ms->format,
      .subresourceRange = { vk_format_aspects(ms->format), 0U, 1U, 0U,
                            ms->layer_count },
   };
   return disp->CreateImageView(dev, &view_info, NULL, &ms->view);
}

const struct pvr_image_view *
pvr_volcanic_implicit_ms_view(struct pvr_device *device,
                              const struct pvr_image_view *view,
                              VkSampleCountFlagBits samples)
{
   struct pvr_image *image = container_of(view->vk.image, struct pvr_image, vk);
   /* Depth and stencil can come from different views of the same image. */
   VkFormat format = vk_format_is_depth_or_stencil(image->vk.format)
                        ? image->vk.format : view->vk.format;
   if (vk_format_get_ycbcr_info(format))
      format = vk_external_format_to_efr_format(format);
   struct pvr_volcanic_implicit_ms *ms;

   simple_mtx_lock(&device->volcanic.implicit_ms_mtx);
   for (ms = image->implicit_ms; ms; ms = ms->next) {
      if (ms->format == format && ms->samples == samples &&
          ms->level == view->vk.base_mip_level &&
          ms->layer == view->vk.base_array_layer &&
          ms->layer_count == view->vk.layer_count)
         break;
   }
   if (!ms) {
      ms = vk_zalloc(&device->vk.alloc, sizeof(*ms), 8U,
                     VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
      if (ms) {
         ms->format = format;
         ms->samples = samples;
         ms->level = view->vk.base_mip_level;
         ms->layer = view->vk.base_array_layer;
         ms->layer_count = view->vk.layer_count;
         ms->flags = image->vk.create_flags & VK_IMAGE_CREATE_PROTECTED_BIT;
         if (init_implicit_ms(device, ms, view->vk.extent) == VK_SUCCESS) {
            ms->next = image->implicit_ms;
            image->implicit_ms = ms;
         } else {
            destroy_implicit_ms(device, ms);
            ms = NULL;
         }
      }
   }
   simple_mtx_unlock(&device->volcanic.implicit_ms_mtx);

   return ms ? pvr_image_view_from_handle(ms->view) : NULL;
}

void pvr_volcanic_implicit_ms_finish(struct pvr_device *device,
                                     struct pvr_image *image)
{
   struct pvr_volcanic_implicit_ms *ms = image->implicit_ms;
   image->implicit_ms = NULL;
   while (ms) {
      struct pvr_volcanic_implicit_ms *next = ms->next;
      destroy_implicit_ms(device, ms);
      ms = next;
   }
}
