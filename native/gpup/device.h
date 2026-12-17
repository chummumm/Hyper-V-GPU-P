// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/types.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#ifndef __packed
#define __packed __attribute__((packed))
#define GPUP_UNDEF_PACKED
#endif
#include "d3dkmthk.h"
#ifdef GPUP_UNDEF_PACKED
#undef __packed
#undef GPUP_UNDEF_PACKED
#endif
#include "transport.h"
#include "arl_abi.h"
#include "nodes.h"
// One resident allocation: batch and completion marker, four row stores,
// a bounded slice buffer and direct-MV storage. Pictures use separate GEM objects.
enum { VIDEO_MARKER = 16384, VIDEO_WORDS = VIDEO_MARKER / 4 - 16, UNIT = 65536, INPUT = 5 * UNIT, POOL = INPUT + 32 * UNIT, MAX_SURFACES = 32 };
struct gpu {
   bool failed, pending, can_query_state;
   unsigned node, pending_node;
   int fd;
   struct d3dkmthandle adapter, dev, context, blt, queue, alloc;
   struct d3dkmt_createsynchronizationobject2 fence;
   uint8_t *mem;
   uint32_t span;
   uint64_t done;
   volatile __u64 *ready;
};
static uint64_t monotonic_us(void) {
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (uint64_t)t.tv_sec*1000000 + t.tv_nsec/1000;
}

// The monitored fence is written by WDDM. UINT64_MAX denotes removal,
// never a successful completion. Retry signal interruptions to the same
// deadline, without making every small job pay a half-millisecond sleep.
static bool wait_for(volatile __u64 *p, uint64_t value) {
   if (!p) return false;
   uint64_t current=__atomic_load_n(p,__ATOMIC_ACQUIRE);
   if (current>=value) return current!=UINT64_MAX;
   // Pipeline consumers often arrive after completion. Only read the
   // clock on the slow path. Back off for larger batches to cut wakeups.
   uint64_t start=monotonic_us(), elapsed=0;
   do {
      usleep(elapsed<125 ? 20 : elapsed<600 ? 90 : elapsed<2000 ? 200 : 500);
      current=__atomic_load_n(p,__ATOMIC_ACQUIRE);
      if (current>=value) return current!=UINT64_MAX;
      elapsed=monotonic_us()-start;
   } while (elapsed<1500000);
   return false;
}
static int drop_context(struct gpu *g, struct d3dkmthandle *handle) {
   if (!handle->v) return 0;
   struct d3dkmt_destroycontext dc = {*handle};
   if (GPUP_CALL(g->fd, DESTROYCONTEXT, &dc) < 0) return -1;
   handle->v = 0;
   return 0;
}

// Stop the queues before tearing down referenced objects. On a failed
// destroy, shutdown retries and uses synchronous allocation destruction.
static int stop_queues(struct gpu *g) {
   int rc = drop_context(g, &g->blt);
   rc |= drop_context(g, &g->context);
   if (!rc) g->pending = false;
   return rc;
}
static int fail_hw(struct gpu *g) {
   g->failed = true;
   if (stop_queues(g)) perror("retire queue");
   return -1;
}
static int shutdown_hw(struct gpu *g) {
   int rc = stop_queues(g);
   bool released = true;
   if (g->alloc.v) {
      struct d3dkmt_destroyallocation2 del = {.device = g->dev,
                                              .allocations = (uintptr_t)&g->alloc,
                                              .alloc_count = 1,
                                              .flags.synchronous_destroy = 1};
      if (GPUP_CALL(g->fd, DESTROYALLOCATION2, &del) < 0) {
         perror("destroy heap");
         released = false;
         rc = -1;
      }
   }
   if (released)
      free(g->mem);
   if (g->queue.v) {
      struct d3dddi_destroypagingqueue dp = {g->queue};
      if (GPUP_CALL(g->fd, DESTROYPAGINGQUEUE, &dp) < 0)
         rc = -1;
   }
   if (g->fence.sync_object.v) {
      struct d3dkmt_destroysynchronizationobject df = {g->fence.sync_object};
      if (GPUP_CALL(g->fd, DESTROYSYNCHRONIZATIONOBJECT, &df) < 0)
         rc = -1;
   }
   if (g->dev.v) {
      struct d3dkmt_destroydevice dd = {g->dev};
      if (GPUP_CALL(g->fd, DESTROYDEVICE, &dd) < 0)
         rc = -1;
   }
   if (g->adapter.v) {
      struct d3dkmt_closeadapter ca = {g->adapter};
      if (GPUP_CALL(g->fd, CLOSEADAPTER, &ca) < 0)
         rc = -1;
   }
   if (g->fd >= 0)
      close(g->fd);
   *g = (struct gpu){.fd = -1};
   return rc;
}
#define DX(op, arg)                                                                                     \
   do {                                                                                                 \
      if (GPUP_CALL(fd, op, &arg) < 0) {                                                             \
         perror(#op);                                                                                   \
         goto fail;                                                                                     \
      }                                                                                                 \
   } while (0)
static int create_queue(struct gpu *g, unsigned node, struct d3dkmthandle *out) {
   struct gpup_metadata m;
   if (read_node(g->fd, g->adapter, node, &m) < 0 || !matches_node(&m, node))
      return -1;
   struct arl_context data;
   uint32_t hwid = 0;
   arl_pack_context(&data, node, getpid(), &hwid);
   struct d3dkmt_createcontextvirtual c = {
       .device = g->dev, .node_ordinal = node, .priv_drv_data = (uintptr_t)&data, .priv_drv_data_size = sizeof data};
   if (GPUP_CALL(g->fd, CREATECONTEXTVIRTUAL, &c) < 0) return -1;
   *out = c.context;
   return 0;
}

static int init_hw(struct gpu *g, int render_fd, uint32_t span, unsigned node) {
   if (node > 5 || !span || span % UNIT)
      return -1;
   g->node = node;
   struct gpup_info info = {0};
#define GPUP_REQUIRE(name, id) | (1ull << (id))
   // GETDEVICESTATE is optional so an older DRM module can still run normal jobs.
   const uint64_t diagnostics = 1ull << GPUP_OP_GETDEVICESTATE;
   const uint64_t required = (0 GPUP_OPS(GPUP_REQUIRE)) & ~diagnostics;
#undef GPUP_REQUIRE
   if (ioctl(render_fd, DRM_IOCTL_GPUP_INFO, &info) != 0 || info.abi != GPUP_ABI ||
       !(info.flags & GPUP_CAP_GEM_BIND) || (info.operations & required) != required)
      return -1;
   g->can_query_state = !!(info.operations & diagnostics);
   int fd = g->fd = fcntl(render_fd, F_DUPFD_CLOEXEC, 0);
   if (fd < 0)
      return -1;
   struct d3dkmt_adapterinfo a[16] = {0};
   struct d3dkmt_enumadapters3 list = {.adapter_count = 16, .adapters = (uintptr_t)a};
   DX(ENUMADAPTERS3, list);
   if (list.adapter_count != 1)
      goto fail;
   g->adapter = a[0].adapter_handle;
   uint32_t ids[7] = {};
   struct d3dkmt_queryadapterinfo q = {.adapter = g->adapter,
                                       .type = 31,
                                       .private_data = (uintptr_t)ids,
                                       .private_data_size = sizeof ids};
   DX(QUERYADAPTERINFO, q);
   if (ids[1] != 0x8086 || ids[2] != 0x7d67)
      goto fail;
   struct d3dkmt_createdevice dev = {.adapter = g->adapter};
   DX(CREATEDEVICE, dev);
   g->dev = dev.device;
   if (create_queue(g, node, &g->context)) {
      if (node != 4 || create_queue(g, 1, &g->context)) goto fail;
      g->node = node = 1;
   }
   g->fence.device = g->dev;
   g->fence.info.type = _D3DDDI_MONITORED_FENCE;
   DX(CREATESYNCHRONIZATIONOBJECT, g->fence);
   if (!g->fence.info.monitored_fence.fence_cpu_virtual_address ||
       *g->fence.info.monitored_fence.fence_cpu_virtual_address)
      goto fail;
   struct d3dkmt_createpagingqueue pq = {.device = g->dev};
   DX(CREATEPAGINGQUEUE, pq);
   g->queue = pq.paging_queue;
   volatile __u64 *ready = (void *)(uintptr_t)pq.fence_cpu_virtual_address;
   g->ready = ready;
   g->span = span;
   g->mem = aligned_alloc(UNIT, span);
   if (!g->mem || (uintptr_t)g->mem > ((1ull << 47) - span))
      goto fail;
   memset(g->mem, 0, span);
   struct d3dkmt_createstandardallocation heap = {.type = _D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP,
                                                  .existing_heap_data.size = span};
   struct d3dddi_allocationinfo2 ai = {.sysmem = (uintptr_t)g->mem};
   struct d3dkmt_createallocation ca = {.device = g->dev,
                                        .standard_allocation = (uintptr_t)&heap,
                                        .alloc_count = 1,
                                        .allocation_info = (uintptr_t)&ai,
                                        .flags = {.standard_allocation = 1, .existing_sysmem = 1}};
   DX(CREATEALLOCATION, ca);
   g->alloc = ai.allocation;
   struct d3dddi_mapgpuvirtualaddress map = {.paging_queue = g->queue,
                                             .base_address = (uintptr_t)g->mem,
                                             .allocation = g->alloc,
                                             .size_in_pages = span / 4096,
                                             .protection.write = 1};
   DX(MAPGPUVIRTUALADDRESS, map);
   if (map.virtual_address != (uintptr_t)g->mem || !wait_for(ready, map.paging_fence_value))
      goto fail;
   struct d3dddi_makeresident mr = {
       .paging_queue = g->queue, .alloc_count = 1, .allocation_list = (uintptr_t)&g->alloc};
   DX(MAKERESIDENT, mr);
   if (!wait_for(ready, mr.paging_fence_value))
      goto fail;
   fprintf(stderr, "native-video device=8086:7d67 node=%u heap=%u\n", node, span);
   return 0;
fail:
   shutdown_hw(g);
   return -1;
}
static int submit_on(struct gpu *g, unsigned words, unsigned node) {
   bool blt = node == 2 && g->node == 0;
   if (g->failed || g->pending || (!blt && g->node != node) || (blt && !g->blt.v))
      return -1;
   uint64_t base = (uintptr_t)g->mem, target = base + (g->node ? VIDEO_MARKER : 4096), value = g->done + 1;
   struct arl_header header;
   arl_pack_header(&header, node, g->fence.info.monitored_fence.fence_gpu_virtual_address, value);
   if (words > (g->node ? VIDEO_WORDS : 1000))
      return -1;
   const uint32_t flush[8] = {0x13004003u,
                              (uint32_t)target,
                              (uint32_t)(target >> 32),
                              (uint32_t)value,
                              0x13579bdfu,
                              0x05000000u,
                              0,
                              0};
   // On the render node emit PIPE_CONTROL with CS stall, render target
   // flush and a PPGTT post-sync write. Video uses MI_FLUSH_DW instead.
   const uint32_t render_flush[8] = {
       0x7a000004u, (1u << 20) | (1u << 14) | (node == 5 ? 0 : (1u << 12)),
       (uint32_t)target, (uint32_t)(target >> 32),
       (uint32_t)value, 0x13579bdfu, 0x05000000u, 0};
   memcpy(g->mem + 4 * words, node == 0 || node == 5 ? render_flush : flush, sizeof flush);
   __sync_synchronize();
   struct d3dkmt_submitcommand submit = {.command_buffer = base,
                                         .command_length = ((words + 9u) & ~1u) * 4,
                                         .broadcast_context_count = 1,
                                         .broadcast_context = {blt ? g->blt : g->context},
                                         .priv_drv_data = (uintptr_t)&header,
                                         .priv_drv_data_size = sizeof header};
   if (GPUP_CALL(g->fd, SUBMITCOMMAND, &submit) < 0) {
      perror("submit");
      return fail_hw(g);
   }
   g->pending_node = node;
   g->pending = true;
   return 0;
}

static int submit_hw(struct gpu *g, unsigned words) {
   return submit_on(g, words, g->node);
}

// Query before retiring the context. Log only offsets within our own heap,
// never process virtual addresses. Failure to obtain details is non-fatal.
static void report_device_state(struct gpu *g) {
   if (!g->can_query_state) return;
   struct d3dkmt_getdevicestate state = {
      .device = g->dev, .state_type = _D3DKMT_DEVICESTATE_EXECUTION};
   int status = GPUP_CALL(g->fd, GETDEVICESTATE, &state);
   int execution = status < 0 ? -errno : (int)state.execution_state;
   state = (struct d3dkmt_getdevicestate){
      .device = g->dev, .state_type = _D3DKMT_DEVICESTATE_PAGE_FAULT};
   if (GPUP_CALL(g->fd, GETDEVICESTATE, &state) < 0) {
      fprintf(stderr, "native-video state=%d page_fault_query=%d\n", execution, errno);
      return;
   }
   const struct d3dkmt_devicepagefault_state *f=&state.page_fault_state;
   uint64_t va=f->faulted_virtual_address, off=va-(uintptr_t)g->mem;
   const char *region=off<g->span?"heap":va<UNIT?"low":off-g->span<UNIT?"past-end":"other";
   fprintf(stderr,"native-video state=%d region=%s offset=%u write=%d flags=%x stage=%u specific=%u code=%u\n",
           execution, region, (unsigned)(off<g->span?off:va%UNIT),
           !!(f->page_fault_flags&_DXGK_PAGE_FAULT_WRITE), (unsigned)f->page_fault_flags,
           (unsigned)f->faulted_pipeline_stage, f->fault_error_code.is_device_specific_code,
           (unsigned)f->fault_error_code.device_specific_code);
}

// The queue owns the batch and all its references until this fence passes.
static int complete_hw(struct gpu *g) {
   if (!g->pending || g->failed)
      return -1;
   uint64_t value = g->done + 1;
   if (!wait_for(g->fence.info.monitored_fence.fence_cpu_virtual_address, value)) {
      __u64 seen = __atomic_load_n(g->fence.info.monitored_fence.fence_cpu_virtual_address, __ATOMIC_ACQUIRE);
      fprintf(stderr, "native-video fence %s node=%u expected=%llu observed=%llu\n",
              seen == UINT64_MAX ? "removed" : "timeout", g->pending_node,
              (unsigned long long)value, seen);
      report_device_state(g);
      return fail_hw(g);
   }
   __sync_synchronize();
   volatile uint32_t *r = (void *)(g->mem + (g->node ? VIDEO_MARKER : 4096));
   g->pending = false;
   if (r[-1] || r[0] != (uint32_t)value || r[1] != 0x13579bdfu || r[2]) {
      fprintf(stderr, "native-video marker mismatch node=%u expected=%u observed=%u\n",
              g->pending_node, (unsigned)value, r[0]);
      return fail_hw(g);
   }
   g->done = value;
   return 0;
}

static int run_hw(struct gpu *g, unsigned words) {
   return submit_hw(g, words) ? -1 : complete_hw(g);
}
