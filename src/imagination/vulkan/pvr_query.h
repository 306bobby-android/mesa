/*
 * Copyright © 2022 Imagination Technologies Ltd.
 *
 * based in part on anv driver which is:
 * Copyright © 2015 Intel Corporation
 *
 * based in part on radv driver which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PVR_QUERY_H
#define PVR_QUERY_H

#include "vk_object.h"
#include "util/u_thread.h"

#include "pvr_common.h"

struct pvr_device;

/* A timestamp whose value is read from its completion fence once it signals.
 *
 * Fences on different kernel timelines may be signaled out of order, but a
 * timestamp must not precede one recorded before it on the same queue. A merged
 * fence cannot be used for that, because merging keeps only the newest fence of
 * each timeline and its time may be the earlier one.
 */
struct pvr_volcanic_ts {
   uint32_t refs;
   uint32_t depth;
   int fd;
   /* Earliest time this timestamp may report. */
   uint64_t floor_ns;
   /* Zero until the fence signals. */
   uint64_t time_ns;
   struct pvr_volcanic_ts *prev;
};

/* Values a pipeline statistics query can return, in the order of their bits. */
enum pvr_query_stat {
   PVR_STAT_IA_VERTICES,
   PVR_STAT_IA_PRIMITIVES,
   PVR_STAT_VS_INVOCATIONS,
   PVR_STAT_GS_INVOCATIONS,
   PVR_STAT_GS_PRIMITIVES,
   PVR_STAT_CLIPPING_INVOCATIONS,
   PVR_STAT_CLIPPING_PRIMITIVES,
   PVR_STAT_FS_INVOCATIONS,
   PVR_STAT_TCS_PATCHES,
   PVR_STAT_TES_INVOCATIONS,
   PVR_STAT_CS_INVOCATIONS,
   PVR_STAT_COUNT,
};

#define PVR_QUERY_MAX_VALUES PVR_STAT_COUNT

struct pvr_query_stats {
   uint64_t values[PVR_STAT_COUNT];
   /* Lowest number of samples that share an invocation, zero without draws. */
   uint32_t fragment_samples;
};

/* A draw only adds to one counter. These are the ones a statistics query has in
 * its hidden pool, so that it can overlap with an occlusion query.
 */
enum pvr_query_fragment_slot {
   /* Draws that also count for an occlusion query that began earlier. */
   PVR_FRAGMENT_SLOT_SHARED,
   PVR_FRAGMENT_SLOT_ALONE,
   /* The rest of an occlusion query that outlives the statistics query. */
   PVR_FRAGMENT_SLOT_AFTER,
   /* A power of two, as the hardware addresses the counters in blocks. */
   PVR_FRAGMENT_SLOT_COUNT = 4,
};

/* Another counter that belongs to a query. */
struct pvr_query_stats_source {
   const struct pvr_query_stats_source *next;
   const struct pvr_query_pool *pool;
   uint32_t query;
};

struct pvr_query_stats_end {
   struct pvr_query_stats recorded;
   const struct pvr_query_stats_source *sources;
};

struct pvr_query_pool {
   struct vk_object_base base;

   /* Stride of result_buffer to get to the start of the results for the next
    * Phantom.
    */
   uint32_t result_stride;

   VkQueryType query_type;
   uint32_t query_count;
   uint32_t query_report_count;

   /* Bytes between consecutive queries' results in result_buffer. */
   uint32_t result_elem_stride;

   struct pvr_suballoc_bo *result_buffer;
   struct pvr_suballoc_bo *availability_buffer;

   VkQueryPipelineStatisticFlags statistics;
   /* Hidden occlusion pool, to count the fragments of a statistics pool. */
   struct pvr_query_pool *fragment_pool;

   mtx_t volcanic_ts_mtx;
   bool volcanic_ts_mtx_init;
   int *volcanic_pending_fds;
   struct pvr_volcanic_ts **volcanic_pending_ts;
   uint32_t volcanic_gpu_copy_pending;
};

struct pvr_query_info {
   enum pvr_query_type type;

   struct {
      bool is_dynamic_render : 1;
      bool is_suspend : 1;
   };

   union {
      struct {
         uint32_t num_query_indices;
         struct pvr_suballoc_bo *index_bo;
         uint32_t num_queries;
         struct pvr_suballoc_bo *availability_bo;
      } availability_write;

      struct {
         VkQueryPool query_pool;
         uint32_t first_query;
         uint32_t query_count;
      } reset_query_pool;

      struct {
         VkQueryPool query_pool;
         uint32_t first_query;
         uint32_t query_count;
         VkBuffer dst_buffer;
         VkDeviceSize dst_offset;
         VkDeviceSize stride;
         VkQueryResultFlags flags;
      } copy_query_results;
   };
};

VK_DEFINE_NONDISP_HANDLE_CASTS(pvr_query_pool,
                               base,
                               VkQueryPool,
                               VK_OBJECT_TYPE_QUERY_POOL)

VkResult pvr_query_get_results(struct pvr_device *device,
                               struct pvr_query_pool *pool,
                               uint32_t query_idx,
                               bool wait,
                               uint64_t values_out[PVR_QUERY_MAX_VALUES],
                               uint32_t *value_count_out,
                               bool *available_out);

VkResult pvr_query_get_single_result(struct pvr_device *device,
                                     struct pvr_query_pool *pool,
                                     uint32_t query_idx,
                                     bool wait,
                                     uint64_t *value_out,
                                     bool *available_out);

void pvr_query_pool_write_xfb_result(struct pvr_query_pool *pool,
                                     uint32_t query_idx,
                                     uint64_t prims_written,
                                     uint64_t prims_needed);

void pvr_query_pool_add_occlusion(struct pvr_device *device,
                                  struct pvr_query_pool *pool,
                                  uint32_t query_idx,
                                  const struct pvr_query_stats_source *sources);

void pvr_query_pool_write_stats(struct pvr_device *device,
                                struct pvr_query_pool *pool,
                                uint32_t query_idx,
                                const struct pvr_query_stats *submitted,
                                const struct pvr_query_stats_end *end);

bool pvr_query_pool_defer_volcanic_ts(struct pvr_device *device,
                                      struct pvr_query_pool *pool,
                                      uint32_t query_idx,
                                      int sync_fd,
                                      struct pvr_volcanic_ts *ts);

struct pvr_volcanic_ts *pvr_volcanic_ts_create(int sync_fd,
                                               uint64_t floor_ns,
                                               struct pvr_volcanic_ts *prev);
bool pvr_volcanic_ts_get_value(struct pvr_volcanic_ts *ts, uint64_t *value_out);
void pvr_volcanic_ts_unref(struct pvr_volcanic_ts *ts);

bool pvr_query_pool_defer_volcanic_occlusion(struct pvr_device *device,
                                             struct pvr_query_pool *pool,
                                             uint32_t first_query,
                                             uint32_t query_count,
                                             int sync_fd);

void pvr_query_pool_clear_volcanic_ts(struct pvr_query_pool *pool,
                                      uint32_t first_query,
                                      uint32_t query_count);

VkResult pvr_query_pool_resolve_volcanic_ts(struct pvr_device *device,
                                            struct pvr_query_pool *pool,
                                            uint32_t query_idx,
                                            bool wait);

VkResult pvr_query_pool_wait_volcanic_pending(struct pvr_device *device,
                                              struct pvr_query_pool *pool,
                                              uint32_t first_query,
                                              uint32_t query_count);

void pvr_write_query_to_buffer(uint8_t *buffer,
                               VkQueryResultFlags flags,
                               uint32_t idx,
                               uint64_t value);

#ifdef PVR_PER_ARCH

VkResult PVR_PER_ARCH(device_create_compute_query_programs)(
   struct pvr_device *device);

#   define pvr_arch_device_create_compute_query_programs \
      PVR_PER_ARCH(device_create_compute_query_programs)

void PVR_PER_ARCH(device_destroy_compute_query_programs)(
   struct pvr_device *device);

#   define pvr_arch_device_destroy_compute_query_programs \
      PVR_PER_ARCH(device_destroy_compute_query_programs)

#endif

#endif /* PVR_QUERY_H*/
