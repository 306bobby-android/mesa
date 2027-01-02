/*
 * Copyright © 2027 306bobby-android
 *
 * SPDX-License-Identifier: MIT
 */

/* Residency codes. Sparse resources have a second address range which is bound
 * to zeros where the resource is bound and to a pattern elsewhere, see
 * pvr_sparse.c. Views of sparse images get a second texture state for it. This
 * finds that from the first one, because descriptors only have room for it in
 * the copy for the TPU. See pco_nir_lower_sparse() for the shaders.
 */

#include "pvr_volcanic_residency.h"

#include <string.h>

#include "pco/pco_data.h"
#include "pvr_bo.h"
#include "pvr_buffer.h"
#include "pvr_device.h"
#include "pvr_formats.h"
#include "pvr_image.h"
#include "pvr_sparse.h"
#include "pvr_volcanic_csb.h"
#include "pvr_volcanic_private.h"
#include "util/hash_table.h"
#include "util/u_atomic.h"
#include "vk_format.h"

/* WORD0 to WORD2. */
#define KEY_SIZE (3U * sizeof(uint64_t))

struct residency_state {
   uint64_t key[3];
   uint32_t ref_count;
   struct pvr_suballoc_bo *bo;
   uint32_t index;
};

static uint32_t key_hash(const void *key)
{
   return _mesa_hash_data(key, KEY_SIZE);
}

static bool key_equal(const void *a, const void *b)
{
   return !memcmp(a, b, KEY_SIZE);
}

void pvr_volcanic_residency_init(struct pvr_device *device)
{
   u_rwlock_init(&device->volcanic.residency.lock);
   list_inithead(&device->volcanic.residency.buffers);
   device->volcanic.residency.states = NULL;
   device->volcanic.residency.count = 0U;
}

void pvr_volcanic_residency_finish(struct pvr_device *device)
{
   if (device->volcanic.residency.states) {
      hash_table_foreach (device->volcanic.residency.states, entry) {
         struct residency_state *res = entry->data;
         pvr_bo_suballoc_free(res->bo);
         vk_free(&device->vk.alloc, res);
      }
      _mesa_hash_table_destroy(device->volcanic.residency.states, NULL);
   }
   u_rwlock_destroy(&device->volcanic.residency.lock);
}

bool pvr_volcanic_residency_view(const struct pvr_image *image,
                                 VkFormat format,
                                 struct pvr_volcanic_tex_image_info *info)
{
   static const VkFormat formats[] = {
      VK_FORMAT_R8_UNORM,
      VK_FORMAT_R8G8_UNORM,
      VK_FORMAT_R8G8B8A8_UNORM,
      VK_FORMAT_R16G16B16A16_UNORM,
      VK_FORMAT_R32G32B32A32_SFLOAT,
   };
   const uint32_t size = vk_format_get_blocksize(format);

   /* The stencil of D24S8 has one byte per texel, but not the pattern. */
   if (!image->residency.offset || image->residency.texel_size != size)
      return false;

   VkFormat residency_format = formats[util_logbase2(size)];
   if (vk_format_is_compressed(format)) {
      residency_format = size == 8U ? VK_FORMAT_BC1_RGBA_UNORM_BLOCK
                                    : VK_FORMAT_BC2_UNORM_BLOCK;
   }

   info->texformat = pvr_arch_get_tex_format(residency_format);
   info->srgb = false;
   info->astc_ldr = false;
   info->fmt_flags = 0U;
   info->alpha_lsb = false;
   pvr_volcanic_compose_tex_swizzle(residency_format, NULL, info->swiz);
   info->texaddr = PVR_DEV_ADDR_OFFSET(info->texaddr, image->residency.offset);
   return true;
}

VkResult pvr_volcanic_residency_add(struct pvr_device *device,
                                    const struct pvr_image_descriptor *state,
                                    const uint64_t words[static 4])
{
   VkResult result = VK_SUCCESS;

   u_rwlock_wrlock(&device->volcanic.residency.lock);
   if (!device->volcanic.residency.states) {
      device->volcanic.residency.states =
         _mesa_hash_table_create(NULL, key_hash, key_equal);
      if (!device->volcanic.residency.states) {
         result = vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
         goto out;
      }
   }

   struct hash_entry *entry =
      _mesa_hash_table_search(device->volcanic.residency.states, state);
   if (entry) {
      ((struct residency_state *)entry->data)->ref_count++;
      goto out;
   }

   struct residency_state *res = vk_zalloc(&device->vk.alloc, sizeof(*res), 8U,
                                           VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!res) {
      result = vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      goto out;
   }
   result = pvr_bo_suballoc(&device->suballoc_texture_state,
                            4U * sizeof(uint64_t), 32U, false, &res->bo);
   if (result != VK_SUCCESS) {
      vk_free(&device->vk.alloc, res);
      goto out;
   }

   memcpy(pvr_bo_suballoc_get_map_addr(res->bo), words, 4U * sizeof(uint64_t));
   memcpy(res->key, state, KEY_SIZE);
   res->ref_count = 1U;
   res->index = (res->bo->dev_addr.addr -
                 device->heaps.texture_state_heap->base_addr.addr) >> 4;
   _mesa_hash_table_insert(device->volcanic.residency.states, res->key, res);
   p_atomic_inc(&device->volcanic.residency.count);

out:
   u_rwlock_wrunlock(&device->volcanic.residency.lock);
   return result;
}

void pvr_volcanic_residency_remove(struct pvr_device *device,
                                   const struct pvr_image_descriptor *state)
{
   if (!p_atomic_read(&device->volcanic.residency.count))
      return;

   u_rwlock_wrlock(&device->volcanic.residency.lock);
   struct hash_entry *entry =
      device->volcanic.residency.states
         ? _mesa_hash_table_search(device->volcanic.residency.states, state)
         : NULL;
   if (entry) {
      struct residency_state *res = entry->data;
      if (!--res->ref_count) {
         _mesa_hash_table_remove(device->volcanic.residency.states, entry);
         p_atomic_dec(&device->volcanic.residency.count);
         pvr_bo_suballoc_free(res->bo);
         vk_free(&device->vk.alloc, res);
      }
   }
   u_rwlock_wrunlock(&device->volcanic.residency.lock);
}

void pvr_volcanic_residency_add_buffer(struct pvr_device *device,
                                       struct pvr_buffer *buffer)
{
   u_rwlock_wrlock(&device->volcanic.residency.lock);
   list_addtail(&buffer->residency.link, &device->volcanic.residency.buffers);
   p_atomic_inc(&device->volcanic.residency.count);
   u_rwlock_wrunlock(&device->volcanic.residency.lock);
}

void pvr_volcanic_residency_remove_buffer(struct pvr_device *device,
                                          struct pvr_buffer *buffer)
{
   u_rwlock_wrlock(&device->volcanic.residency.lock);
   list_del(&buffer->residency.link);
   p_atomic_dec(&device->volcanic.residency.count);
   u_rwlock_wrunlock(&device->volcanic.residency.lock);
}

static void set_link(void *tpu_state, uint32_t link)
{
   memcpy((uint8_t *)tpu_state + PCO_VOLCANIC_RESIDENCY_LINK_BYTE_OFFSET, &link,
          sizeof(link));
}

void pvr_volcanic_residency_link(struct pvr_device *device, void *tpu_state)
{
   if (!p_atomic_read(&device->volcanic.residency.count))
      return;

   uint64_t key[3];
   memcpy(key, tpu_state, KEY_SIZE);
   u_rwlock_rdlock(&device->volcanic.residency.lock);
   if (device->volcanic.residency.states) {
      const struct hash_entry *entry =
         _mesa_hash_table_search(device->volcanic.residency.states, key);
      if (entry)
         set_link(tpu_state, ((const struct residency_state *)entry->data)->index);
   }
   u_rwlock_rdunlock(&device->volcanic.residency.lock);
}

void pvr_volcanic_residency_link_buffer(struct pvr_device *device,
                                        const struct pvr_image_descriptor *shader_state,
                                        bool uniform,
                                        uint64_t words[static 4])
{
   if (!p_atomic_read(&device->volcanic.residency.count) ||
       !shader_state->meta[PCO_IMAGE_META_BUFFER_ELEMS])
      return;

   uint64_t addr = shader_state->words[1] & BITFIELD64_MASK(46);
   uint32_t size;
   if (uniform) {
      size = shader_state->words[0] >> PVR_VOLCANIC_BUFFER_TEXEL_SIZE_SHIFT;
      addr += (uint64_t)shader_state->meta[PCO_VOLCANIC_BUFFER_META_FIRST_TEXEL] * size;
   } else {
      size = (shader_state->meta[PCO_IMAGE_META_PCK_INFO] >>
              PVR_PCK_INFO_BYTES_OFFSET) & BITFIELD_MASK(PVR_PCK_INFO_BYTES_LENGTH);
   }

   u_rwlock_rdlock(&device->volcanic.residency.lock);
   list_for_each_entry (struct pvr_buffer, buffer,
                        &device->volcanic.residency.buffers, residency.link) {
      if (addr - buffer->dev_addr.addr < buffer->vk.size) {
         const uint64_t pages = buffer->residency.offset / PVR_SPARSE_BLOCK_SIZE;
         assert(pages < (1U << (32U - PCO_VOLCANIC_RESIDENCY_LINK_PAGES_SHIFT)));
         set_link(words, (uint32_t)pages << PCO_VOLCANIC_RESIDENCY_LINK_PAGES_SHIFT |
                            size);
         break;
      }
   }
   u_rwlock_rdunlock(&device->volcanic.residency.lock);
}
