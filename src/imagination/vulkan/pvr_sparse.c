/*
 * Copyright © 2027 306bobby-android
 *
 * SPDX-License-Identifier: MIT
 */

#include "pvr_sparse.h"

#include <assert.h>
#include <stdint.h>

#include "pvr_bo.h"
#include "pvr_buffer.h"
#include "pvr_device.h"
#include "pvr_entrypoints.h"
#include "pvr_formats.h"
#include "pvr_image.h"
#include "pvr_physical_device.h"
#include "pvr_winsys.h"
#include "util/bitscan.h"
#include "util/u_math.h"
#include "vk_format.h"
#include "vk_log.h"
#include "vk_queue.h"
#include "vk_sync.h"
#include "vk_util.h"
#include "volcanic/pvr_volcanic_residency.h"

/* A page holds consecutive texels in Morton order, which makes it a box of
 * these texels. 3D images start with cubes of 4x4x4, of which compressed blocks
 * already cover a slice.
 */
static VkExtent3D pvr_sparse_page_extent(uint32_t texel_size,
                                         bool is_3d,
                                         bool compressed)
{
   const uint32_t bits = util_logbase2(PVR_SPARSE_BLOCK_SIZE / texel_size);

   if (!is_3d) {
      return (VkExtent3D){
         .width = 1U << DIV_ROUND_UP(bits, 2U),
         .height = 1U << bits / 2U,
         .depth = 1U,
      };
   }

   const uint32_t slice = compressed ? 0U : 2U;
   const uint32_t cubes = bits - 2U - 2U * slice;
   return (VkExtent3D){
      .width = 1U << (slice + DIV_ROUND_UP(cubes, 3U)),
      .height = 1U << (slice + (cubes + 1U) / 3U),
      .depth = 1U << (2U + cubes / 3U),
   };
}

/* The standard shapes of 64 KB blocks, in texels or compressed blocks. All of
 * them consist of whole pages.
 */
static bool pvr_sparse_block_elements(VkFormat format,
                                      VkImageType type,
                                      uint32_t samples,
                                      VkExtent3D *extent_out)
{
   static const VkExtent3D shapes_2d[][5] = {
      { { 256, 256, 1 }, { 256, 128, 1 }, { 128, 128, 1 }, { 128, 64, 1 }, { 64, 64, 1 } },
      { { 128, 256, 1 }, { 128, 128, 1 }, { 64, 128, 1 }, { 64, 64, 1 }, { 32, 64, 1 } },
      { { 128, 128, 1 }, { 128, 64, 1 }, { 64, 64, 1 }, { 64, 32, 1 }, { 32, 32, 1 } },
      { { 64, 128, 1 }, { 64, 64, 1 }, { 32, 64, 1 }, { 32, 32, 1 }, { 16, 32, 1 } },
   };
   static const VkExtent3D shapes_3d[] = {
      { 64, 32, 32 }, { 32, 32, 32 }, { 32, 32, 16 }, { 32, 16, 16 }, { 16, 16, 16 },
   };
   const uint32_t size = vk_format_get_blocksize(format);

   if (!util_is_power_of_two_nonzero(size) || size > 16U ||
       !util_is_power_of_two_nonzero(samples) || samples > 8U)
      return false;

   if (type == VK_IMAGE_TYPE_2D)
      *extent_out = shapes_2d[util_logbase2(samples)][util_logbase2(size)];
   else if (type == VK_IMAGE_TYPE_3D && samples == 1U)
      *extent_out = shapes_3d[util_logbase2(size)];
   else
      return false;
   return true;
}

static bool pvr_sparse_block_extent(VkFormat format,
                                    VkImageType type,
                                    uint32_t samples,
                                    VkExtent3D *extent_out)
{
   if (!pvr_sparse_block_elements(format, type, samples, extent_out))
      return false;
   extent_out->width *= vk_format_get_blockwidth(format);
   extent_out->height *= vk_format_get_blockheight(format);
   return true;
}

bool pvr_sparse_image_supported(const struct pvr_physical_device *pdevice,
                                const VkPhysicalDeviceImageFormatInfo2 *info)
{
   const VkPhysicalDeviceExternalImageFormatInfo *external =
      vk_find_struct_const(info->pNext,
                           PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);

   if (!(info->flags & (VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                        VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                        VK_IMAGE_CREATE_SPARSE_ALIASED_BIT)))
      return true;

   if (!pdevice->ws->features.sparse_binding ||
       (info->flags & (VK_IMAGE_CREATE_DISJOINT_BIT |
                       VK_IMAGE_CREATE_PROTECTED_BIT)) ||
       info->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT ||
       (info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) ||
       (external && external->handleType))
      return false;

   /* The TPU reads a decoded copy of BC6H and BC7 images, which doesn't change
    * with their memory. Volumes are decoded by the CPU, which can't access
    * sparse images.
    */
   if (pvr_vk_format_is_bptc(info->format) &&
       (info->type == VK_IMAGE_TYPE_3D ||
        (info->flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)))
      return false;

   if (!(info->flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT))
      return true;

   VkExtent3D extent;
   return info->tiling == VK_IMAGE_TILING_OPTIMAL &&
          vk_format_get_plane_count(info->format) == 1U &&
          !vk_format_get_ycbcr_info(info->format) &&
          pvr_sparse_block_extent(info->format, info->type, 1U, &extent);
}

void pvr_GetPhysicalDeviceSparseImageFormatProperties2(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSparseImageFormatInfo2 *pFormatInfo,
   uint32_t *pPropertyCount,
   VkSparseImageFormatProperties2 *pProperties)
{
   VK_OUTARRAY_MAKE_TYPED(VkSparseImageFormatProperties2,
                          out,
                          pProperties,
                          pPropertyCount);
   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = pFormatInfo->format,
      .type = pFormatInfo->type,
      .tiling = pFormatInfo->tiling,
      .usage = pFormatInfo->usage,
      .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
               VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT,
   };
   VkImageFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };
   VkExtent3D extent;

   if (pvr_GetPhysicalDeviceImageFormatProperties2(physicalDevice,
                                                   &info,
                                                   &props) != VK_SUCCESS ||
       !(props.imageFormatProperties.sampleCounts & pFormatInfo->samples) ||
       !pvr_sparse_block_extent(pFormatInfo->format,
                                pFormatInfo->type,
                                pFormatInfo->samples,
                                &extent))
      return;

   vk_outarray_append_typed (VkSparseImageFormatProperties2, &out, p) {
      p->properties = (VkSparseImageFormatProperties){
         .aspectMask = vk_format_aspects(pFormatInfo->format),
         .imageGranularity = extent,
      };
   }
}

/* Levels smaller than a block share pages and are bound together. */
static uint32_t pvr_sparse_image_tail_lod(const struct pvr_image *image,
                                          const VkExtent3D *block)
{
   uint32_t level;

   for (level = 0U; level < image->vk.mip_levels; level++) {
      const VkExtent3D extent = vk_image_mip_level_extent(&image->vk, level);
      if (extent.width < block->width || extent.height < block->height ||
          extent.depth < block->depth)
         break;
   }
   return level;
}

static void
pvr_sparse_image_requirements(const struct pvr_image *image,
                              uint32_t *count,
                              VkSparseImageMemoryRequirements2 *requirements)
{
   VK_OUTARRAY_MAKE_TYPED(VkSparseImageMemoryRequirements2,
                          out,
                          requirements,
                          count);
   const struct pvr_image_plane *plane = &image->planes[0];
   VkExtent3D block;

   if (!(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) ||
       !pvr_sparse_block_extent(image->vk.format,
                                image->vk.image_type,
                                image->vk.samples,
                                &block))
      return;

   const uint32_t tail_lod = pvr_sparse_image_tail_lod(image, &block);
   const bool has_tail = tail_lod < image->vk.mip_levels;
   const VkDeviceSize tail_offset =
      has_tail ? plane->mip_levels[tail_lod].offset : 0U;

   vk_outarray_append_typed (VkSparseImageMemoryRequirements2, &out, r) {
      r->memoryRequirements = (VkSparseImageMemoryRequirements){
         .formatProperties = {
            .aspectMask = image->vk.aspects,
            .imageGranularity = block,
         },
         .imageMipTailFirstLod = tail_lod,
         .imageMipTailSize =
            has_tail ? align64(align64(plane->layer_size, PVR_SPARSE_BLOCK_SIZE) -
                                  tail_offset,
                               PVR_SPARSE_IMAGE_BLOCK_SIZE)
                     : 0U,
         .imageMipTailOffset = tail_offset,
         .imageMipTailStride =
            align64(plane->layer_size, PVR_SPARSE_BLOCK_SIZE),
      };
   }
}

void pvr_GetImageSparseMemoryRequirements2(
   VkDevice device,
   const VkImageSparseMemoryRequirementsInfo2 *pInfo,
   uint32_t *pSparseMemoryRequirementCount,
   VkSparseImageMemoryRequirements2 *pSparseMemoryRequirements)
{
   pvr_sparse_image_requirements(pvr_image_from_handle(pInfo->image),
                                 pSparseMemoryRequirementCount,
                                 pSparseMemoryRequirements);
}

void pvr_GetDeviceImageSparseMemoryRequirements(
   VkDevice _device,
   const VkDeviceImageMemoryRequirements *pInfo,
   uint32_t *pSparseMemoryRequirementCount,
   VkSparseImageMemoryRequirements2 *pSparseMemoryRequirements)
{
   VK_FROM_HANDLE(pvr_device, device, _device);
   struct pvr_image image = { 0 };

   vk_image_init(&device->vk, &image.vk, pInfo->pCreateInfo);
   if (pvr_image_init(device, pInfo->pCreateInfo, &image) == VK_SUCCESS) {
      pvr_sparse_image_requirements(&image,
                                    pSparseMemoryRequirementCount,
                                    pSparseMemoryRequirements);
   } else {
      *pSparseMemoryRequirementCount = 0U;
   }
   pvr_image_fini(device, &image);
   vk_image_finish(&image.vk);
}

#define PVR_SPARSE_PAGES_SIZE (4U * 1024U * 1024U)

/* Gets memory full of zeros, or of texels with different red and green in the
 * format that reads them, see pvr_volcanic_residency_view().
 */
static VkResult pvr_sparse_get_pages(struct pvr_device *device,
                                     uint32_t texel_size,
                                     struct pvr_bo **bo_out)
{
   static const uint32_t patterns[][4] = {
      { 0x00000000, 0x00000000, 0x00000000, 0x00000000 },
      { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff },
      { 0x00ff00ff, 0x00ff00ff, 0x00ff00ff, 0x00ff00ff },
      { 0x000000ff, 0x000000ff, 0x000000ff, 0x000000ff },
      /* Also a red BC1 block. */
      { 0x0000f800, 0x00000000, 0x0000f800, 0x00000000 },
      /* R32G32B32A32_SFLOAT and BC2. */
      { 0x3f800000, 0x00000000, 0x0000f800, 0x00000000 },
   };
   const uint32_t index = texel_size ? util_logbase2(texel_size) + 1U : 0U;
   STATIC_ASSERT(ARRAY_SIZE(patterns) == ARRAY_SIZE(device->sparse_pages));
   VkResult result = VK_SUCCESS;

   simple_mtx_lock(&device->sparse_mtx);
   if (!device->sparse_pages[index]) {
      struct pvr_bo *bo;
      result = pvr_bo_alloc(device,
                            device->heaps.general_heap,
                            PVR_SPARSE_PAGES_SIZE,
                            PVR_SPARSE_BLOCK_SIZE,
                            PVR_BO_ALLOC_FLAG_CPU_MAPPED,
                            &bo);
      if (result == VK_SUCCESS) {
         uint32_t *map = bo->bo->map;
         for (uint32_t i = 0U; i < PVR_SPARSE_PAGES_SIZE / 4U; i++)
            map[i] = patterns[index][i % 4U];
         device->sparse_pages[index] = bo;
      }
   }
   *bo_out = device->sparse_pages[index];
   simple_mtx_unlock(&device->sparse_mtx);
   return result;
}

static VkResult pvr_sparse_set_residency(struct pvr_device *device,
                                         struct pvr_winsys_vma *vma,
                                         const struct pvr_sparse_residency *residency,
                                         uint64_t offset,
                                         uint64_t size,
                                         bool bound)
{
   struct pvr_bo *pages;
   VkResult result;

   if (!residency->offset)
      return VK_SUCCESS;

   result = pvr_sparse_get_pages(device, bound ? 0U : residency->texel_size, &pages);
   size = align64(size, PVR_SPARSE_BLOCK_SIZE);
   for (uint64_t i = 0U; i < size && result == VK_SUCCESS;
        i += PVR_SPARSE_PAGES_SIZE) {
      result = device->ws->ops->vma_bind_sparse(vma,
                                                residency->offset + offset + i,
                                                pages->bo,
                                                0U,
                                                MIN2(size - i, PVR_SPARSE_PAGES_SIZE));
   }
   return result;
}

static VkResult pvr_sparse_reserve(struct pvr_device *device,
                                   struct pvr_winsys_heap *heap,
                                   pvr_dev_addr_t replay_addr,
                                   uint64_t size,
                                   struct pvr_sparse_residency *residency,
                                   struct pvr_winsys_vma **vma_out)
{
   const struct pvr_winsys_ops *ops = device->ws->ops;
   struct pvr_winsys_vma *vma;

   VkResult result;

   size = align64(size, PVR_SPARSE_BLOCK_SIZE);
   if (residency->texel_size) {
      residency->offset = size;
      size *= 2U;
   }
   if (replay_addr.addr)
      result = ops->heap_alloc_addr(heap, replay_addr, size, &vma);
   else
      result = ops->heap_alloc(heap, size, PVR_SPARSE_BLOCK_SIZE, &vma);
   if (result != VK_SUCCESS)
      return result;

   result = ops->vma_map_sparse(vma);
   if (result != VK_SUCCESS) {
      ops->heap_free(vma);
      return result;
   }

   result = pvr_sparse_set_residency(device, vma, residency, 0U,
                                     residency->offset, false);
   if (result != VK_SUCCESS) {
      ops->vma_unmap(vma);
      ops->heap_free(vma);
      return result;
   }

   *vma_out = vma;
   return VK_SUCCESS;
}

VkResult pvr_sparse_buffer_init(struct pvr_device *device,
                                struct pvr_buffer *buffer)
{
   const VkBufferUsageFlags2KHR texel_usage =
      VK_BUFFER_USAGE_2_UNIFORM_TEXEL_BUFFER_BIT_KHR |
      VK_BUFFER_USAGE_2_STORAGE_TEXEL_BUFFER_BIT_KHR;
   if (device->vk.enabled_features.shaderResourceResidency &&
       (buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT) &&
       (buffer->vk.usage & texel_usage))
      buffer->residency.texel_size = 4U;

   /* The padding that other buffers have in their memory. */
   VkResult result =
      pvr_sparse_reserve(device,
                         pvr_buffer_heap(device, buffer),
                         buffer->replay_addr,
                         align64(buffer->vk.size, PVR_SPARSE_BLOCK_SIZE) +
                            PVR_SPARSE_BLOCK_SIZE,
                         &buffer->residency,
                         &buffer->vma);
   if (result != VK_SUCCESS)
      return result;

   buffer->dev_addr = buffer->vma->dev_addr;
   buffer->vk.device_address = buffer->dev_addr.addr;
   if (buffer->residency.offset)
      pvr_volcanic_residency_add_buffer(device, buffer);
   return VK_SUCCESS;
}

VkResult pvr_sparse_image_init(struct pvr_device *device,
                               struct pvr_image *image)
{
   if (device->vk.enabled_features.shaderResourceResidency &&
       (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT))
      image->residency.texel_size = vk_format_get_blocksize(image->vk.format);

   VkResult result = pvr_sparse_reserve(device,
                                        device->heaps.general_heap,
                                        PVR_DEV_ADDR(0U),
                                        image->total_size,
                                        &image->residency,
                                        &image->vma);
   if (result != VK_SUCCESS)
      return result;

   image->dev_addr = image->vma->dev_addr;
   return pvr_image_alias_planes(device, image);
}

static VkResult pvr_sparse_bind(struct pvr_device *device,
                                struct pvr_winsys_vma *vma,
                                const struct pvr_sparse_residency *residency,
                                uint64_t offset,
                                uint64_t size,
                                VkDeviceMemory memory,
                                uint64_t memory_offset)
{
   VK_FROM_HANDLE(pvr_device_memory, mem, memory);

   VkResult result =
      pvr_sparse_set_residency(device, vma, residency, offset, size, mem != NULL);
   if (result != VK_SUCCESS)
      return result;

   return device->ws->ops->vma_bind_sparse(vma,
                                           offset,
                                           mem ? mem->bo : NULL,
                                           mem ? memory_offset : 0U,
                                           size);
}

/* The size of a tail is rounded up to whole blocks, which may reach into the
 * next layer.
 */
static VkResult pvr_sparse_bind_opaque(struct pvr_device *device,
                                       const struct pvr_image *image,
                                       const VkSparseMemoryBind *bind)
{
   const uint64_t image_size =
      image->residency.offset ? image->residency.offset : image->vma->size;
   uint64_t size = MIN2(bind->size, image_size - bind->resourceOffset);

   if (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) {
      const uint64_t stride =
         align64(image->planes[0].layer_size, PVR_SPARSE_BLOCK_SIZE);
      size = MIN2(size, stride - bind->resourceOffset % stride);
   }
   return pvr_sparse_bind(device, image->vma, &image->residency,
                          bind->resourceOffset, size, bind->memory, bind->memoryOffset);
}

static uint64_t pvr_sparse_morton(const VkOffset3D *coord,
                                  const VkExtent3D *extent,
                                  bool is_3d,
                                  bool compressed)
{
   /* Blocks are aligned to the 4x4x4 cubes that come first. */
   const uint32_t first_xy = is_3d && !compressed ? 4U : 1U;
   const uint32_t first_z = is_3d ? 4U : 1U;
   unsigned shift = is_3d ? (compressed ? 2U : 6U) : 0U;
   uint64_t index = 0U;

   assert(!((coord->x | coord->y) & (first_xy - 1U)));
   assert(!(coord->z & (first_z - 1U)));

   for (unsigned i = 0U;
        (first_xy << i) < MAX2(extent->width, extent->height) ||
        (first_z << i) < extent->depth;
        i++) {
      if ((first_xy << i) < extent->width)
         index |= (uint64_t)!!(coord->x & (first_xy << i)) << shift++;
      if ((first_xy << i) < extent->height)
         index |= (uint64_t)!!(coord->y & (first_xy << i)) << shift++;
      if ((first_z << i) < extent->depth)
         index |= (uint64_t)!!(coord->z & (first_z << i)) << shift++;
   }
   return index;
}

static VkResult pvr_sparse_bind_blocks(struct pvr_device *device,
                                       const struct pvr_image *image,
                                       const VkSparseImageMemoryBind *bind)
{
   const struct pvr_image_plane *plane = &image->planes[0];
   const struct pvr_mip_level *level =
      &plane->mip_levels[bind->subresource.mipLevel];
   const bool is_3d = image->vk.image_type == VK_IMAGE_TYPE_3D;
   const bool compressed = vk_format_is_block_compressed(image->vk.format);
   const uint32_t cpp = vk_format_get_blocksize(image->vk.format);
   const uint32_t bw = vk_format_get_blockwidth(image->vk.format);
   const uint32_t bh = vk_format_get_blockheight(image->vk.format);
   const uint64_t base = plane->offset + level->offset +
                         bind->subresource.arrayLayer * plane->layer_size;
   const VkExtent3D level_extent = {
      .width = level->pitch / cpp,
      .height = level->height_pitch,
      .depth = level->size / ((uint64_t)level->pitch * level->height_pitch *
                              image->vk.samples),
   };
   VkExtent3D block;
   ASSERTED bool ok = pvr_sparse_block_elements(image->vk.format,
                                                image->vk.image_type,
                                                image->vk.samples,
                                                &block);
   assert(ok);
   const VkExtent3D page =
      pvr_sparse_page_extent(cpp * image->vk.samples, is_3d, compressed);
   const uint32_t px = block.width / page.width;
   const uint32_t py = block.height / page.height;
   const uint32_t pages = PVR_SPARSE_IMAGE_BLOCK_SIZE / PVR_SPARSE_BLOCK_SIZE;
   assert(px * py * (block.depth / page.depth) == pages);

   const uint32_t nx = DIV_ROUND_UP(bind->extent.width, block.width * bw);
   const uint32_t ny = DIV_ROUND_UP(bind->extent.height, block.height * bh);
   const uint32_t nz = DIV_ROUND_UP(bind->extent.depth, block.depth);
   uint64_t run_offset = 0U, run_memory = 0U, run_size = 0U;
   uint64_t memory_offset = bind->memoryOffset;

   for (uint32_t i = 0U; i < nx * ny * nz; i++) {
      uint64_t offsets[PVR_SPARSE_IMAGE_BLOCK_SIZE / PVR_SPARSE_BLOCK_SIZE];

      for (uint32_t j = 0U; j < pages; j++) {
         const VkOffset3D coord = {
            .x = bind->offset.x / bw + i % nx * block.width + j % px * page.width,
            .y = bind->offset.y / bh + i / nx % ny * block.height +
                 j / px % py * page.height,
            .z = bind->offset.z + i / (nx * ny) * block.depth +
                 j / (px * py) * page.depth,
         };
         const uint64_t offset =
            base + pvr_sparse_morton(&coord, &level_extent, is_3d, compressed) *
                      image->vk.samples * cpp;
         assert(offset % PVR_SPARSE_BLOCK_SIZE == 0U);

         /* A block has its pages in the order of their addresses. The order is
          * the same in all images, and a block of most formats is contiguous.
          */
         uint32_t k = j;
         for (; k && offsets[k - 1U] > offset; k--)
            offsets[k] = offsets[k - 1U];
         offsets[k] = offset;
      }

      for (uint32_t j = 0U; j < pages; j++) {
         if (run_size && offsets[j] == run_offset + run_size) {
            run_size += PVR_SPARSE_BLOCK_SIZE;
         } else {
            if (run_size) {
               VkResult result = pvr_sparse_bind(device, image->vma,
                                                 &image->residency, run_offset,
                                                 run_size, bind->memory,
                                                 run_memory);
               if (result != VK_SUCCESS)
                  return result;
            }
            run_offset = offsets[j];
            run_memory = memory_offset;
            run_size = PVR_SPARSE_BLOCK_SIZE;
         }
         memory_offset += PVR_SPARSE_BLOCK_SIZE;
      }
   }

   return run_size ? pvr_sparse_bind(device, image->vma, &image->residency,
                                     run_offset, run_size,
                                     bind->memory, run_memory)
                   : VK_SUCCESS;
}

/**
 * \brief Does the sparse binds of a submission from the CPU.
 *
 * The kernel changes the page tables right away, so the semaphores that the
 * binds wait for have to be signaled first.
 */
VkResult pvr_sparse_submit_binds(struct pvr_device *device,
                                 const struct vk_queue_submit *submit)
{
   VkResult result;

   if (!submit->buffer_bind_count && !submit->image_opaque_bind_count &&
       !submit->image_bind_count)
      return VK_SUCCESS;

   result = vk_sync_wait_many(&device->vk,
                              submit->wait_count,
                              submit->waits,
                              VK_SYNC_WAIT_COMPLETE,
                              UINT64_MAX);
   if (result != VK_SUCCESS)
      return result;

   for (uint32_t i = 0U; i < submit->buffer_bind_count; i++) {
      const VkSparseBufferMemoryBindInfo *info = &submit->buffer_binds[i];
      VK_FROM_HANDLE(pvr_buffer, buffer, info->buffer);

      for (uint32_t j = 0U; j < info->bindCount; j++) {
         const VkSparseMemoryBind *bind = &info->pBinds[j];
         result = pvr_sparse_bind(device, buffer->vma, &buffer->residency,
                                  bind->resourceOffset,
                                  bind->size, bind->memory, bind->memoryOffset);
         if (result != VK_SUCCESS)
            return result;
      }
   }

   for (uint32_t i = 0U; i < submit->image_opaque_bind_count; i++) {
      const VkSparseImageOpaqueMemoryBindInfo *info =
         &submit->image_opaque_binds[i];
      VK_FROM_HANDLE(pvr_image, image, info->image);

      for (uint32_t j = 0U; j < info->bindCount; j++) {
         result = pvr_sparse_bind_opaque(device, image, &info->pBinds[j]);
         if (result != VK_SUCCESS)
            return result;
      }
   }

   for (uint32_t i = 0U; i < submit->image_bind_count; i++) {
      const VkSparseImageMemoryBindInfo *info = &submit->image_binds[i];

      for (uint32_t j = 0U; j < info->bindCount; j++) {
         result = pvr_sparse_bind_blocks(device,
                                         pvr_image_from_handle(info->image),
                                         &info->pBinds[j]);
         if (result != VK_SUCCESS)
            return result;
      }
   }

   return VK_SUCCESS;
}
