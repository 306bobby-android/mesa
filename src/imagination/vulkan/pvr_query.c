/*
 * Copyright © 2022 Imagination Technologies Ltd.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * 'pvr_write_query_to_buffer()' and 'pvr_wait_for_available()' based on anv:
 * Copyright © 2015 Intel Corporation
 */

#include "pvr_query.h"

#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include "hwdef/pvr_hw_utils.h"
#include "pvr_bo.h"
#include "pvr_csb.h"
#include "pvr_device.h"
#include "pvr_device_info.h"
#include "pvr_entrypoints.h"
#include "pvr_hw_pass.h"
#include "pvr_macros.h"
#include "pvr_pass.h"
#include "pvr_physical_device.h"
#include "pvr_xfb.h"
#include "volcanic/pvr_volcanic_diag_telemetry.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/os_file.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"
#include "vk_log.h"
#include "vk_object.h"

static uint32_t pvr_reports_per_query(const struct pvr_query_pool *pool)
{
   switch (pool->query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
   case VK_QUERY_TYPE_TIMESTAMP:
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
      return 1u;

   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      /* {prims written, prims needed} */
      return 2u;

   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      return util_bitcount(pool->statistics);

   default:
      return 0;
   }
}

static VkResult pvr_occlusion_query_pool_setup(struct pvr_device *device,
                                               struct pvr_query_pool *pool)
{
   const uint32_t core_count = device->pdevice->dev_runtime_info.core_count;

   /* Consecutive ISPCTL.VISREG values select 8-byte counters on Volcanic,
    * independent of the requested Vulkan result width.
    */
   pool->result_elem_stride =
      device->pdevice->dev_info.ident.arch == PVR_DEVICE_ARCH_VOLCANIC
         ? sizeof(uint64_t)
         : sizeof(uint32_t);
   const uint64_t result_size =
      (uint64_t)pool->query_count * pool->result_elem_stride;
   const uint64_t stride = ALIGN_POT(result_size, ROGUE_OQUERY_ALIGN);
   if (!core_count || stride > UINT32_MAX / core_count)
      return vk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   pool->result_stride = stride;

   /* Each Phantom writes to a separate offset within the vis test heap so
    * allocate space for the total number of Phantoms.
    */
   return pvr_bo_suballoc(&device->suballoc_vis_test,
                          pool->result_stride * core_count,
                          ROGUE_OQUERY_ALIGN,
                          false,
                          &pool->result_buffer);
}

static VkResult pvr_xfb_query_pool_setup(struct pvr_device *device,
                                         struct pvr_query_pool *pool)
{
   /* Store full 64-bit {written, needed} pairs on Volcanic; 16B matches
    * PVR_XFB_QUERY_RESULT_ALIGN.
    */
   const uint32_t counter_size =
      device->pdevice->dev_info.ident.arch == PVR_DEVICE_ARCH_VOLCANIC
         ? sizeof(uint64_t)
         : pvr_xfb_get_counter_bytes(&device->pdevice->dev_info);
   const uint32_t cache_line_size =
      pvr_get_slc_cache_line_size(&device->pdevice->dev_info);
   const uint32_t elem_size =
      ALIGN_POT(pool->query_report_count * counter_size,
                PVR_XFB_QUERY_RESULT_ALIGN);
   const uint64_t result_buffer_alloc_size =
      (uint64_t)pool->query_count * elem_size;

   pool->result_elem_stride = elem_size;

   if (result_buffer_alloc_size > UINT32_MAX)
      return vk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   return pvr_bo_suballoc(&device->suballoc_general,
                          result_buffer_alloc_size,
                          cache_line_size,
                          true,
                          &pool->result_buffer);
}

static VkResult pvr_timestamp_query_pool_setup(struct pvr_device *device,
                                               struct pvr_query_pool *pool)
{
   const uint32_t cache_line_size =
      pvr_get_slc_cache_line_size(&device->pdevice->dev_info);
   const uint64_t alloc_size = (uint64_t)pool->query_count * sizeof(uint64_t);

   pool->result_elem_stride = sizeof(uint64_t);
   pool->result_stride = (uint32_t)alloc_size;

   if (alloc_size > UINT32_MAX)
      return vk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   return pvr_bo_suballoc(&device->suballoc_general,
                          alloc_size,
                          cache_line_size,
                          true,
                          &pool->result_buffer);
}

static VkResult pvr_query_pool_setup(struct pvr_device *device,
                                     struct pvr_query_pool *pool)
{
   pool->query_report_count = pvr_reports_per_query(pool);
   if (!pool->query_report_count)
      return vk_error(device, VK_ERROR_FEATURE_NOT_PRESENT);

   switch (pool->query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
      return pvr_occlusion_query_pool_setup(device, pool);

   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      return pvr_xfb_query_pool_setup(device, pool);

   case VK_QUERY_TYPE_TIMESTAMP:
      return pvr_timestamp_query_pool_setup(device, pool);

   default:
      UNREACHABLE("Unsupported query type");
   }
}

static inline void
pvr_occlusion_query_pool_cleanup(const struct pvr_query_pool *pool)
{
   pvr_bo_suballoc_free(pool->result_buffer);
}

static inline void
pvr_xfb_query_pool_cleanup(const struct pvr_query_pool *pool)
{
   pvr_bo_suballoc_free(pool->result_buffer);
}

static inline void pvr_query_pool_cleanup(const struct pvr_query_pool *pool)
{
   if (!pool)
      return;

   switch (pool->query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
      pvr_occlusion_query_pool_cleanup(pool);
      break;

   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      pvr_xfb_query_pool_cleanup(pool);
      break;

   case VK_QUERY_TYPE_TIMESTAMP:
      pvr_bo_suballoc_free(pool->result_buffer);
      break;

   default:
      break;
   }
}

VkResult pvr_CreateQueryPool(VkDevice _device,
                             const VkQueryPoolCreateInfo *pCreateInfo,
                             const VkAllocationCallbacks *pAllocator,
                             VkQueryPool *pQueryPool)
{
   VK_FROM_HANDLE(pvr_device, device, _device);
   struct pvr_query_pool *pool;
   uint32_t query_size;
   VkResult result;

   pool = vk_object_alloc(&device->vk,
                          pAllocator,
                          sizeof(*pool),
                          VK_OBJECT_TYPE_QUERY_POOL);
   if (!pool)
      return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   pool->query_count = pCreateInfo->queryCount;
   pool->query_type = pCreateInfo->queryType;
   pool->statistics = pool->query_type == VK_QUERY_TYPE_PIPELINE_STATISTICS
                         ? pCreateInfo->pipelineStatistics &
                              BITFIELD_MASK(PVR_STAT_COUNT)
                         : 0U;
   pool->fragment_pool = NULL;
   query_size = pCreateInfo->queryCount * sizeof(uint32_t);

   result = pvr_query_pool_setup(device, pool);
   if (result != VK_SUCCESS)
      goto err_free_pool;

   result = pvr_bo_suballoc(&device->suballoc_general,
                            query_size,
                            sizeof(uint32_t),
                            true,
                            &pool->availability_buffer);
   if (result != VK_SUCCESS)
      goto err_query_pool_cleanup;

   if (mtx_init(&pool->volcanic_ts_mtx, mtx_plain) != thrd_success) {
      pvr_bo_suballoc_free(pool->availability_buffer);
      result = vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      goto err_query_pool_cleanup;
   }
   pool->volcanic_ts_mtx_init = true;
   pool->volcanic_pending_fds = NULL;
   pool->volcanic_pending_ts = NULL;
   pool->volcanic_gpu_copy_pending = 0U;

   if (pool->statistics & BITFIELD_BIT(PVR_STAT_FS_INVOCATIONS)) {
      const VkQueryPoolCreateInfo fragment_info = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_OCCLUSION,
         .queryCount = pool->query_count * PVR_FRAGMENT_SLOT_COUNT,
      };
      VkQueryPool fragment_pool;
      result = pvr_CreateQueryPool(_device, &fragment_info, pAllocator,
                                   &fragment_pool);
      if (result != VK_SUCCESS) {
         pvr_DestroyQueryPool(_device, pvr_query_pool_to_handle(pool), pAllocator);
         return result;
      }
      pool->fragment_pool = pvr_query_pool_from_handle(fragment_pool);
   }

   *pQueryPool = pvr_query_pool_to_handle(pool);

   if (pCreateInfo->flags & VK_QUERY_POOL_CREATE_RESET_BIT_KHR)
      pvr_ResetQueryPool(_device, *pQueryPool, 0U, pool->query_count);

   return VK_SUCCESS;

err_query_pool_cleanup:
   pvr_query_pool_cleanup(pool);

err_free_pool:
   vk_object_free(&device->vk, pAllocator, pool);

   return result;
}

void pvr_DestroyQueryPool(VkDevice _device,
                          VkQueryPool queryPool,
                          const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(pvr_query_pool, pool, queryPool);
   VK_FROM_HANDLE(pvr_device, device, _device);

   if (!pool)
      return;

   if (pool->volcanic_ts_mtx_init) {
      pvr_query_pool_clear_volcanic_ts(pool, 0U, pool->query_count);
      vk_free(&device->vk.alloc, pool->volcanic_pending_fds);
      vk_free(&device->vk.alloc, pool->volcanic_pending_ts);
      pool->volcanic_pending_fds = NULL;
      pool->volcanic_pending_ts = NULL;
      mtx_destroy(&pool->volcanic_ts_mtx);
      pool->volcanic_ts_mtx_init = false;
   }

   if (pool->fragment_pool)
      pvr_DestroyQueryPool(_device, pvr_query_pool_to_handle(pool->fragment_pool),
                           pAllocator);
   pvr_bo_suballoc_free(pool->availability_buffer);
   pvr_query_pool_cleanup(pool);

   vk_object_free(&device->vk, pAllocator, pool);
}

/* Note: make sure to make the availability buffer's memory defined in
 * accordance to how the device is expected to fill it. We don't make it defined
 * here since that would cover up usage of this function while the underlying
 * buffer region being accessed wasn't expect to have been written by the
 * device.
 */
#define NSEC_PER_SEC UINT64_C(1000000000)
#define PVR_WAIT_TIMEOUT UINT64_C(5)

/* Earlier timestamps on a queue depend only on work that already completed on
 * the GPU by the time a later one resolves, so the host is at most catching up
 * on signaling their fences.
 */
#define PVR_VOLCANIC_TS_ORDER_TIMEOUT_MS 10

/* Timestamps a queue links before it looks for completed ones to unlink. */
#define PVR_VOLCANIC_TS_MAX_DEPTH 64U

/* Queues link timestamps that query pools of other threads resolve. */
static simple_mtx_t volcanic_ts_link_mtx = SIMPLE_MTX_INITIALIZER;

static void pvr_volcanic_ts_unref_locked(struct pvr_volcanic_ts *ts)
{
   while (ts && --ts->refs == 0U) {
      struct pvr_volcanic_ts *prev = ts->prev;
      close(ts->fd);
      free(ts);
      ts = prev;
   }
}

void pvr_volcanic_ts_unref(struct pvr_volcanic_ts *ts)
{
   simple_mtx_lock(&volcanic_ts_link_mtx);
   pvr_volcanic_ts_unref_locked(ts);
   simple_mtx_unlock(&volcanic_ts_link_mtx);
}

static bool pvr_volcanic_ts_get_value_locked(struct pvr_volcanic_ts *ts,
                                             uint64_t *value_out)
{
   uint64_t value = 0ULL;

   for (struct pvr_volcanic_ts *it = ts; it; it = it->prev) {
      if (it->time_ns == 0ULL) {
         struct pollfd pfd = { .fd = it->fd, .events = POLLIN };
         uint64_t time_ns = 0ULL;
         int ret;

         do {
            ret = poll(&pfd, 1, PVR_VOLCANIC_TS_ORDER_TIMEOUT_MS);
         } while (ret < 0 && errno == EINTR);

         if (ret > 0 && pvr_sync_fd_get_signal_time(it->fd, &time_ns) < 0 &&
             it == ts)
            return false;

         /* Without a signal time, use the time completion was observed. */
         if (time_ns == 0ULL)
            time_ns = (uint64_t)os_time_get_nano();
         it->time_ns = MAX2(time_ns, it->floor_ns);
      }
      value = MAX2(value, it->time_ns);
   }

   ts->time_ns = value;
   pvr_volcanic_ts_unref_locked(ts->prev);
   ts->prev = NULL;

   *value_out = value;
   return true;
}

/* Get the value of a timestamp whose completion fence has signaled. Returns
 * false if the GPU work failed.
 */
bool pvr_volcanic_ts_get_value(struct pvr_volcanic_ts *ts, uint64_t *value_out)
{
   simple_mtx_lock(&volcanic_ts_link_mtx);
   const bool ok = pvr_volcanic_ts_get_value_locked(ts, value_out);
   simple_mtx_unlock(&volcanic_ts_link_mtx);
   return ok;
}

/* Takes ownership of the reference to prev only when returning non-NULL. */
struct pvr_volcanic_ts *pvr_volcanic_ts_create(int sync_fd,
                                               uint64_t floor_ns,
                                               struct pvr_volcanic_ts *prev)
{
   struct pvr_volcanic_ts *ts = malloc(sizeof(*ts));
   if (!ts)
      return NULL;

   *ts = (struct pvr_volcanic_ts){
      .refs = 1U,
      .fd = os_dupfd_cloexec(sync_fd),
      .floor_ns = floor_ns,
      .prev = prev,
   };
   if (ts->fd < 0) {
      free(ts);
      return NULL;
   }

   simple_mtx_lock(&volcanic_ts_link_mtx);
   if (prev && prev->depth >= PVR_VOLCANIC_TS_MAX_DEPTH) {
      for (struct pvr_volcanic_ts *it = prev; it; it = it->prev) {
         uint64_t value;
         if (it->time_ns != 0ULL || pvr_sync_fd_poll_ready(it->fd) != 0) {
            (void)pvr_volcanic_ts_get_value_locked(it, &value);
            break;
         }
      }
   } else if (prev) {
      ts->depth = prev->depth + 1U;
   }
   simple_mtx_unlock(&volcanic_ts_link_mtx);
   return ts;
}

static bool pvr_query_pool_ensure_pending_fds_locked(struct pvr_device *device,
                                                     struct pvr_query_pool *pool,
                                                     bool need_ts)
{
   if (!pool->volcanic_pending_fds) {
      int *fds = vk_alloc(&device->vk.alloc,
                          pool->query_count * sizeof(int),
                          8U,
                          VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (!fds)
         return false;
      for (uint32_t i = 0U; i < pool->query_count; i++)
         fds[i] = -1;
      pool->volcanic_pending_fds = fds;
   }
   if (need_ts && !pool->volcanic_pending_ts) {
      pool->volcanic_pending_ts = vk_zalloc(&device->vk.alloc,
                                            pool->query_count *
                                               sizeof(*pool->volcanic_pending_ts),
                                            8U,
                                            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (!pool->volcanic_pending_ts)
         return false;
   }
   return true;
}

static void pvr_query_pool_clear_pending_locked(struct pvr_query_pool *pool,
                                                uint32_t query_idx)
{
   if (pool->volcanic_pending_fds[query_idx] >= 0) {
      close(pool->volcanic_pending_fds[query_idx]);
      pool->volcanic_pending_fds[query_idx] = -1;
   }
   if (pool->volcanic_pending_ts && pool->volcanic_pending_ts[query_idx]) {
      pvr_volcanic_ts_unref(pool->volcanic_pending_ts[query_idx]);
      pool->volcanic_pending_ts[query_idx] = NULL;
   }
}

/* Takes ownership of sync_fd only when returning true. */
bool pvr_query_pool_defer_volcanic_ts(struct pvr_device *device,
                                      struct pvr_query_pool *pool,
                                      uint32_t query_idx,
                                      int sync_fd,
                                      struct pvr_volcanic_ts *ts)
{
   if (!pool || query_idx >= pool->query_count ||
       !pool->volcanic_ts_mtx_init || sync_fd < 0)
      return false;

   mtx_lock(&pool->volcanic_ts_mtx);
   if (!pvr_query_pool_ensure_pending_fds_locked(device, pool, true)) {
      mtx_unlock(&pool->volcanic_ts_mtx);
      return false;
   }

   pvr_query_pool_clear_pending_locked(pool, query_idx);
   pool->volcanic_pending_fds[query_idx] = sync_fd;
   pool->volcanic_pending_ts[query_idx] = ts;
   simple_mtx_lock(&volcanic_ts_link_mtx);
   ts->refs++;
   simple_mtx_unlock(&volcanic_ts_link_mtx);
   mtx_unlock(&pool->volcanic_ts_mtx);
   return true;
}

/* Takes ownership of sync_fd only when returning true. */
bool pvr_query_pool_defer_volcanic_occlusion(struct pvr_device *device,
                                             struct pvr_query_pool *pool,
                                             uint32_t first_query,
                                             uint32_t query_count,
                                             int sync_fd)
{
   if (!pool || !pool->volcanic_ts_mtx_init || sync_fd < 0 ||
       first_query >= pool->query_count || query_count == 0U ||
       query_count > pool->query_count - first_query)
      return false;

   int stack_fds[8];
   int *new_fds = stack_fds;
   if (query_count > ARRAY_SIZE(stack_fds)) {
      new_fds = vk_alloc(&device->vk.alloc,
                         query_count * sizeof(int),
                         8U,
                         VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (!new_fds)
         return false;
   }

   mtx_lock(&pool->volcanic_ts_mtx);
   if (!pvr_query_pool_ensure_pending_fds_locked(device, pool, false)) {
      mtx_unlock(&pool->volcanic_ts_mtx);
      if (new_fds != stack_fds)
         vk_free(&device->vk.alloc, new_fds);
      return false;
   }

   for (uint32_t i = 0U; i < query_count - 1U; i++) {
      int dup_fd = os_dupfd_cloexec(sync_fd);
      if (dup_fd < 0) {
         for (uint32_t j = 0U; j < i; j++)
            close(new_fds[j]);
         mtx_unlock(&pool->volcanic_ts_mtx);
         if (new_fds != stack_fds)
            vk_free(&device->vk.alloc, new_fds);
         return false;
      }
      new_fds[i] = dup_fd;
   }
   new_fds[query_count - 1U] = sync_fd;

   for (uint32_t i = 0U; i < query_count; i++) {
      const uint32_t q = first_query + i;
      if (pool->volcanic_pending_fds[q] >= 0)
         close(pool->volcanic_pending_fds[q]);
      pool->volcanic_pending_fds[q] = new_fds[i];
   }
   mtx_unlock(&pool->volcanic_ts_mtx);

   if (new_fds != stack_fds)
      vk_free(&device->vk.alloc, new_fds);
   return true;
}

void pvr_query_pool_clear_volcanic_ts(struct pvr_query_pool *pool,
                                      uint32_t first_query,
                                      uint32_t query_count)
{
   if (!pool || !pool->volcanic_ts_mtx_init || !pool->volcanic_pending_fds ||
       first_query >= pool->query_count)
      return;

   const uint32_t count = MIN2(query_count, pool->query_count - first_query);
   mtx_lock(&pool->volcanic_ts_mtx);
   for (uint32_t i = 0U; i < count; i++)
      pvr_query_pool_clear_pending_locked(pool, first_query + i);
   mtx_unlock(&pool->volcanic_ts_mtx);
}

/* The application gets this error without the device being marked as lost, so
 * nothing else logs the reason.
 */
static VkResult pvr_query_device_lost(struct pvr_device *device,
                                      uint32_t query_idx,
                                      const char *what,
                                      int value)
{
   mesa_loge("query %u: device lost: %s (%d)", query_idx, what, value);
   return vk_error(device, VK_ERROR_DEVICE_LOST);
}

VkResult pvr_query_pool_resolve_volcanic_ts(struct pvr_device *device,
                                            struct pvr_query_pool *pool,
                                            uint32_t query_idx,
                                            bool wait)
{
   if (!pool || query_idx >= pool->query_count || !pool->volcanic_ts_mtx_init ||
       !pool->volcanic_pending_fds)
      return VK_SUCCESS;

   mtx_lock(&pool->volcanic_ts_mtx);
   int fd = pool->volcanic_pending_fds[query_idx];
   if (fd < 0) {
      mtx_unlock(&pool->volcanic_ts_mtx);
      return VK_SUCCESS;
   }

   bool ready = false;
   struct pollfd pfd = { .fd = fd, .events = POLLIN };
   int ret;
   do {
      ret = poll(&pfd, 1, 0);
   } while (ret < 0 && errno == EINTR);
   if (ret < 0) {
      const int err = errno;
      mtx_unlock(&pool->volcanic_ts_mtx);
      return pvr_query_device_lost(device, query_idx, "fence poll errno", err);
   }
   if (ret > 0) {
      if (pfd.revents & (POLLERR | POLLNVAL)) {
         pvr_query_pool_clear_pending_locked(pool, query_idx);
         mtx_unlock(&pool->volcanic_ts_mtx);
         return pvr_query_device_lost(device,
                                      query_idx,
                                      "fence poll revents",
                                      pfd.revents);
      }
      ready = (pfd.revents & POLLIN) != 0;
   }
   if (!ready && wait) {
      PVR_DIAG_WAIT_SCOPE(PVR_DIAG_WAIT_QUERY);
      const uint64_t abs_timeout =
         os_time_get_absolute_timeout(PVR_WAIT_TIMEOUT * NSEC_PER_SEC);
      for (;;) {
         const uint64_t now = (uint64_t)os_time_get_nano();
         if (now >= abs_timeout) {
            mtx_unlock(&pool->volcanic_ts_mtx);
            return pvr_query_device_lost(device,
                                         query_idx,
                                         "fence timeout, seconds",
                                         (int)PVR_WAIT_TIMEOUT);
         }
         const int timeout_ms =
            (int)MIN2((abs_timeout - now) / 1000000ULL + 1ULL, 1000ULL);
         ret = poll(&pfd, 1, timeout_ms);
         if (ret < 0) {
            if (errno == EINTR)
               continue;
            const int err = errno;
            mtx_unlock(&pool->volcanic_ts_mtx);
            return pvr_query_device_lost(device,
                                         query_idx,
                                         "fence poll errno",
                                         err);
         }
         if (ret > 0) {
            if (pfd.revents & (POLLERR | POLLNVAL)) {
               pvr_query_pool_clear_pending_locked(pool, query_idx);
               mtx_unlock(&pool->volcanic_ts_mtx);
               return pvr_query_device_lost(device,
                                            query_idx,
                                            "fence poll revents",
                                            pfd.revents);
            }
            ready = (pfd.revents & POLLIN) != 0;
            if (ready)
               break;
         }
      }
   }

   if (ready) {
      if (pool->query_type == VK_QUERY_TYPE_TIMESTAMP) {
         if (pool->result_buffer && pool->availability_buffer &&
             pool->volcanic_pending_ts &&
             pool->volcanic_pending_ts[query_idx]) {
            uint64_t ts_ns;
            if (!pvr_volcanic_ts_get_value(
                   pool->volcanic_pending_ts[query_idx], &ts_ns)) {
               pvr_query_pool_clear_pending_locked(pool, query_idx);
               mtx_unlock(&pool->volcanic_ts_mtx);
               return pvr_query_device_lost(device,
                                            query_idx,
                                            "job failed, sync fd",
                                            fd);
            }
            volatile uint64_t *ts_out =
               pvr_bo_suballoc_get_map_addr(pool->result_buffer);
            volatile uint32_t *avail_out =
               pvr_bo_suballoc_get_map_addr(pool->availability_buffer);
            ts_out[query_idx] = ts_ns;
            __sync_synchronize();
            p_atomic_set(&avail_out[query_idx], 1U);
         }
      } else if (pool->availability_buffer) {
         volatile uint32_t *avail_out =
            pvr_bo_suballoc_get_map_addr(pool->availability_buffer);
         __sync_synchronize();
         p_atomic_set(&avail_out[query_idx], 1U);
      }
      pvr_query_pool_clear_pending_locked(pool, query_idx);
   }
   mtx_unlock(&pool->volcanic_ts_mtx);
   return VK_SUCCESS;
}

VkResult pvr_query_pool_wait_volcanic_pending(struct pvr_device *device,
                                              struct pvr_query_pool *pool,
                                              uint32_t first_query,
                                              uint32_t query_count)
{
   if (!pool || !pool->volcanic_ts_mtx_init || !pool->volcanic_pending_fds ||
       first_query >= pool->query_count)
      return VK_SUCCESS;

   const uint32_t count = MIN2(query_count, pool->query_count - first_query);
   for (uint32_t i = 0U; i < count; i++) {
      VkResult res = pvr_query_pool_resolve_volcanic_ts(
         device, pool, first_query + i, true);
      if (res != VK_SUCCESS)
         return res;
   }
   return VK_SUCCESS;
}

static inline bool pvr_query_is_available(const struct pvr_query_pool *pool,
                                          uint32_t query_idx)
{
   volatile uint32_t *available =
      pvr_bo_suballoc_get_map_addr(pool->availability_buffer);
   return p_atomic_read(&available[query_idx]) != 0;
}

/* Note: make sure to make the availability buffer's memory defined in
 * accordance to how the device is expected to fill it. We don't make it defined
 * here since that would cover up usage of this function while the underlying
 * buffer region being accessed wasn't expect to have been written by the
 * device.
 */
/* TODO: Handle device loss scenario properly. */
static VkResult pvr_wait_for_available(struct pvr_device *device,
                                       struct pvr_query_pool *pool,
                                       uint32_t query_idx)
{
   VkResult ts_res =
      pvr_query_pool_resolve_volcanic_ts(device, pool, query_idx, true);
   if (ts_res != VK_SUCCESS)
      return ts_res;

   const uint64_t abs_timeout =
      os_time_get_absolute_timeout(PVR_WAIT_TIMEOUT * NSEC_PER_SEC);

   /* From the Vulkan 1.0 spec:
    *
    *    Commands that wait indefinitely for device execution (namely
    *    vkDeviceWaitIdle, vkQueueWaitIdle, vkWaitForFences or
    *    vkAcquireNextImageKHR with a maximum timeout, and
    *    vkGetQueryPoolResults with the VK_QUERY_RESULT_WAIT_BIT bit set in
    *    flags) must return in finite time even in the case of a lost device,
    *    and return either VK_SUCCESS or VK_ERROR_DEVICE_LOST.
    */
   while (os_time_get_nano() < abs_timeout) {
      if (pvr_query_is_available(pool, query_idx) != 0)
         return VK_SUCCESS;
   }

   return pvr_query_device_lost(device,
                                query_idx,
                                "not available, timeout in seconds",
                                (int)PVR_WAIT_TIMEOUT);
}

#undef NSEC_PER_SEC
#undef PVR_WAIT_TIMEOUT

void pvr_write_query_to_buffer(uint8_t *buffer,
                               VkQueryResultFlags flags,
                               uint32_t idx,
                               uint64_t value)
{
   if (flags & VK_QUERY_RESULT_64_BIT) {
      uint64_t *query_data = (uint64_t *)buffer;
      query_data[idx] = value;
   } else {
      uint32_t *query_data = (uint32_t *)buffer;
      query_data[idx] = value;
   }
}

static void
pvr_occlusion_query_pool_get_result(struct pvr_device *device,
                                    const struct pvr_query_pool *pool,
                                    uint32_t query_idx,
                                    uint64_t *count_out)
{
   const uint8_t *results = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
   const uint32_t core_count = device->pdevice->dev_runtime_info.core_count;
   uint64_t count = 0;

   for (uint32_t i = 0; i < core_count; i++) {
      const void *base = results + pool->result_stride * i;
      if (pool->result_elem_stride == sizeof(uint64_t))
         count += ((const volatile uint64_t *)base)[query_idx];
      else
         count += ((const volatile uint32_t *)base)[query_idx];
   }

   *count_out = count;
}

static void
pvr_xfb_query_pool_get_results(struct pvr_device *device,
                               const struct pvr_query_pool *pool,
                               uint32_t query_idx,
                               uint64_t results_out[2])
{
   const uint8_t *base =
      (const uint8_t *)pvr_bo_suballoc_get_map_addr(pool->result_buffer) +
      (size_t)query_idx * pool->result_elem_stride;

   if (device->pdevice->dev_info.ident.arch == PVR_DEVICE_ARCH_VOLCANIC) {
      const volatile uint64_t *counter_data = (const volatile uint64_t *)base;
      results_out[0] = counter_data[0];
      results_out[1] = counter_data[1];
   } else {
      const volatile uint32_t *counter_data = (const volatile uint32_t *)base;
      for (uint32_t i = 0; i < pool->query_report_count; i++)
         results_out[i] = counter_data[i];
   }
}

void pvr_query_pool_write_xfb_result(struct pvr_query_pool *pool,
                                     uint32_t query_idx,
                                     uint64_t prims_written,
                                     uint64_t prims_needed)
{
   if (!pool || query_idx >= pool->query_count ||
       !pool->result_buffer || !pool->availability_buffer)
      return;

   uint8_t *base = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
   volatile uint64_t *dst =
      (volatile uint64_t *)(base + (size_t)query_idx * pool->result_elem_stride);
   dst[0] = prims_written;
   dst[1] = prims_needed;
   __sync_synchronize();
   volatile uint32_t *available =
      pvr_bo_suballoc_get_map_addr(pool->availability_buffer);
   p_atomic_set(&available[query_idx], 1U);
}

static uint64_t pvr_sum_query_sources(struct pvr_device *device,
                                      const struct pvr_query_stats_source *src)
{
   uint64_t sum = 0U;
   for (; src; src = src->next) {
      uint64_t count;
      pvr_occlusion_query_pool_get_result(device, src->pool, src->query, &count);
      sum += count;
   }
   return sum;
}

/* Only valid once the GPU has written all of these counters. */
void pvr_query_pool_add_occlusion(struct pvr_device *device,
                                  struct pvr_query_pool *pool,
                                  uint32_t query_idx,
                                  const struct pvr_query_stats_source *sources)
{
   if (!pool || query_idx >= pool->query_count ||
       pool->result_elem_stride != sizeof(uint64_t))
      return;
   volatile uint64_t *results = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
   results[query_idx] += pvr_sum_query_sources(device, sources);
}

/* submitted holds what was counted while expanding draws for this submission. */
void pvr_query_pool_write_stats(struct pvr_device *device,
                                struct pvr_query_pool *pool,
                                uint32_t query_idx,
                                const struct pvr_query_stats *submitted,
                                const struct pvr_query_stats_end *end)
{
   if (!pool || query_idx >= pool->query_count)
      return;

   const struct pvr_query_stats *recorded = &end->recorded;
   uint64_t fragments = 0U;
   if (pool->fragment_pool) {
      fragments = pvr_sum_query_sources(device, end->sources);
      /* The hardware counts samples. */
      const uint32_t samples =
         !submitted->fragment_samples ? recorded->fragment_samples
         : !recorded->fragment_samples
            ? submitted->fragment_samples
            : MIN2(submitted->fragment_samples, recorded->fragment_samples);
      fragments = DIV_ROUND_UP(fragments, MAX2(samples, 1U));
   }

   uint8_t *base = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
   volatile uint64_t *dst =
      (volatile uint64_t *)(base + (size_t)query_idx * pool->result_elem_stride);
   u_foreach_bit (stat, pool->statistics) {
      *dst++ = stat == PVR_STAT_FS_INVOCATIONS
                  ? fragments
                  : submitted->values[stat] + recorded->values[stat];
   }
   __sync_synchronize();
   uint32_t *available = pvr_bo_suballoc_get_map_addr(pool->availability_buffer);
   p_atomic_set(&available[query_idx], 1U);
}

static void
pvr_timestamp_query_pool_get_result(const struct pvr_query_pool *pool,
                                    uint32_t query_idx,
                                    uint64_t *result_out)
{
   const volatile uint64_t *ts_data =
      pvr_bo_suballoc_get_map_addr(pool->result_buffer);
   *result_out = ts_data[query_idx];
}

VkResult pvr_query_get_results(struct pvr_device *device,
                               struct pvr_query_pool *pool,
                               uint32_t query_idx,
                               bool wait,
                               uint64_t values_out[PVR_QUERY_MAX_VALUES],
                               uint32_t *value_count_out,
                               bool *available_out)
{
   VkResult ts_res =
      pvr_query_pool_resolve_volcanic_ts(device, pool, query_idx, wait);
   if (ts_res != VK_SUCCESS)
      return ts_res;

   bool is_available = pvr_query_is_available(pool, query_idx);
   if (wait && !is_available) {
      VkResult result = pvr_wait_for_available(device, pool, query_idx);
      if (result != VK_SUCCESS)
         return result;

      is_available = true;
   }

   memset(values_out, 0, PVR_QUERY_MAX_VALUES * sizeof(*values_out));

   switch (pool->query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
      pvr_occlusion_query_pool_get_result(device, pool, query_idx, &values_out[0]);
      *value_count_out = 1U;
      break;

   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
      pvr_xfb_query_pool_get_results(device, pool, query_idx, values_out);
      *value_count_out = pool->query_report_count;
      break;

   case VK_QUERY_TYPE_PIPELINE_STATISTICS: {
      const uint8_t *base = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
      memcpy(values_out, base + (size_t)query_idx * pool->result_elem_stride,
             pool->query_report_count * sizeof(*values_out));
      *value_count_out = pool->query_report_count;
      break;
   }

   case VK_QUERY_TYPE_TIMESTAMP:
      pvr_timestamp_query_pool_get_result(pool, query_idx, &values_out[0]);
      *value_count_out = 1U;
      break;

   default:
      UNREACHABLE("Unsupported query type");
   }

   *available_out = is_available;
   return VK_SUCCESS;
}

VkResult pvr_query_get_single_result(struct pvr_device *device,
                                     struct pvr_query_pool *pool,
                                     uint32_t query_idx,
                                     bool wait,
                                     uint64_t *value_out,
                                     bool *available_out)
{
   uint64_t values[PVR_QUERY_MAX_VALUES] = { 0ULL };
   uint32_t count = 0U;
   VkResult result = pvr_query_get_results(device,
                                           pool,
                                           query_idx,
                                           wait,
                                           values,
                                           &count,
                                           available_out);
   if (result == VK_SUCCESS)
      *value_out = values[0];
   return result;
}

VkResult pvr_GetQueryPoolResults(VkDevice _device,
                                 VkQueryPool queryPool,
                                 uint32_t firstQuery,
                                 uint32_t queryCount,
                                 size_t dataSize,
                                 void *pData,
                                 VkDeviceSize stride,
                                 VkQueryResultFlags flags)
{
   VK_FROM_HANDLE(pvr_query_pool, pool, queryPool);
   VK_FROM_HANDLE(pvr_device, device, _device);
   VG(volatile uint32_t *available =
         pvr_bo_suballoc_get_map_addr(pool->availability_buffer));
   VG(volatile uint32_t *query_results =
      pvr_bo_suballoc_get_map_addr(pool->result_buffer));
   const uint32_t core_count = device->pdevice->dev_runtime_info.core_count;
   uint8_t *data = (uint8_t *)pData;
   VkResult result = VK_SUCCESS;

   /* TODO: Instead of making the memory defined here for valgrind, to better
    * catch out of bounds access and other memory errors we should move them
    * where where the query buffers are changed by the driver or device (e.g.
    * "vkCmdResetQueryPool()", "vkGetQueryPoolResults()", etc.).
    */

   VG(VALGRIND_MAKE_MEM_DEFINED(&available[firstQuery],
                                queryCount * sizeof(uint32_t)));

   if (pool->query_type == VK_QUERY_TYPE_OCCLUSION) {
      for (uint32_t i = 0; i < core_count; i++) {
         VG(VALGRIND_MAKE_MEM_DEFINED(
            (const uint8_t *)query_results + i * pool->result_stride +
               firstQuery * pool->result_elem_stride,
            queryCount * pool->result_elem_stride));
      }
   } else {
      VG(VALGRIND_MAKE_MEM_DEFINED(
         &((const uint8_t *)query_results)[firstQuery * pool->result_elem_stride],
         queryCount * pool->result_elem_stride));
   }

   for (uint32_t i = 0; i < queryCount; i++) {
      const uint32_t query_idx = firstQuery + i;
      bool is_available = false;
      uint64_t values[PVR_QUERY_MAX_VALUES] = { 0ULL };
      uint32_t value_count = 0U;

      VkResult qres = pvr_query_get_results(
         device,
         pool,
         query_idx,
         (flags & VK_QUERY_RESULT_WAIT_BIT) != 0,
         values,
         &value_count,
         &is_available);
      if (qres != VK_SUCCESS)
         return qres;

      if (is_available || (flags & VK_QUERY_RESULT_PARTIAL_BIT)) {
         for (uint32_t r = 0; r < value_count; r++)
            pvr_write_query_to_buffer(data, flags, r, values[r]);
      } else {
         result = VK_NOT_READY;
      }

      if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT)
         pvr_write_query_to_buffer(data, flags, value_count, is_available);

      data += stride;
   }

   VG(VALGRIND_MAKE_MEM_UNDEFINED(&available[firstQuery],
                                  queryCount * sizeof(uint32_t)));

   if (pool->query_type == VK_QUERY_TYPE_OCCLUSION) {
      for (uint32_t i = 0; i < core_count; i++) {
         VG(VALGRIND_MAKE_MEM_UNDEFINED(
            (const uint8_t *)query_results + i * pool->result_stride +
               firstQuery * pool->result_elem_stride,
            queryCount * pool->result_elem_stride));
      }
   } else {
      VG(VALGRIND_MAKE_MEM_UNDEFINED(
         &((const uint8_t *)query_results)[firstQuery * pool->result_elem_stride],
         queryCount * pool->result_elem_stride));
   }

   return result;
}

void pvr_ResetQueryPool(VkDevice _device,
                        VkQueryPool queryPool,
                        uint32_t firstQuery,
                        uint32_t queryCount)
{
   VK_FROM_HANDLE(pvr_query_pool, pool, queryPool);
   pvr_query_pool_clear_volcanic_ts(pool, firstQuery, queryCount);
   uint32_t *availability =
      pvr_bo_suballoc_get_map_addr(pool->availability_buffer);

   memset(availability + firstQuery, 0, sizeof(uint32_t) * queryCount);

   if (pool->query_type == VK_QUERY_TYPE_OCCLUSION) {
      VK_FROM_HANDLE(pvr_device, device, _device);
      uint8_t *results = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
      results += firstQuery * pool->result_elem_stride;
      for (uint32_t i = 0; i < device->pdevice->dev_runtime_info.core_count; i++)
         memset(results + pool->result_stride * i, 0,
                queryCount * pool->result_elem_stride);
   } else if (pool->query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT ||
              pool->query_type == VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT ||
              pool->query_type == VK_QUERY_TYPE_PIPELINE_STATISTICS) {
      uint8_t *results = pvr_bo_suballoc_get_map_addr(pool->result_buffer);
      memset(results + (size_t)firstQuery * pool->result_elem_stride,
             0,
             (size_t)queryCount * pool->result_elem_stride);
      if (pool->fragment_pool) {
         pvr_ResetQueryPool(_device, pvr_query_pool_to_handle(pool->fragment_pool),
                            firstQuery * PVR_FRAGMENT_SLOT_COUNT,
                            queryCount * PVR_FRAGMENT_SLOT_COUNT);
      }
   }
}
