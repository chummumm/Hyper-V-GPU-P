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
#include "nodes.h"
#include "backend.h"
// One resident allocation: batch and completion marker, four row stores,
// a bounded slice buffer and direct-MV storage. Pictures use separate GEM objects.
enum { VIDEO_MARKER = 16384, VIDEO_WORDS = VIDEO_MARKER / 4 - 16, UNIT = 65536, INPUT = 5 * UNIT, POOL = INPUT + 32 * UNIT, MAX_SURFACES = 32 };
// A VA display owns this group under its session mutex. Its contexts
// share a device address space, never a command buffer or timeline.
struct device_group {
   unsigned refs;
   uint64_t next_timeline;
   struct gpup_routes routes;
   struct d3dkmthandle adapter, dev;
   const struct gpup_backend *hw;
};
struct gpu {
   struct device_group *group;
   bool failed, pending, can_query_state, can_wait_gpu;
   const struct gpup_backend *hw;
   enum gpup_engine purpose, role;
   struct gpup_routes routes;
   unsigned node, pending_node, blt_node;
   int fd;
   struct d3dkmthandle adapter, dev, context, blt, queue, alloc;
   struct d3dkmt_createsynchronizationobject2 fence;
   uint8_t *mem;
   uint32_t span;
   bool extended_decode; // VVC can carry 64 slices with separate weighted lists.
   uint64_t done;
   // Names are scoped to a live device. A host handle can be recycled
   // when a producer context is replaced while a consumer stays open.
   uint64_t timeline, waited_timeline, waited_value, waits_reused;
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
   bool last=!g->group || !--g->group->refs;
   if (last && g->dev.v) {
      struct d3dkmt_destroydevice dd = {g->dev};
      if (GPUP_CALL(g->fd, DESTROYDEVICE, &dd) < 0)
         rc = -1;
   }
   if (last && g->adapter.v) {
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
// Querying identity and metadata never creates a device or a GPU context.
// Enumeration returns handles even when the adapter count is unsupported.
struct gpup_identity {
   struct d3dkmthandle adapter;
   uint32_t vendor, device, flags;
};
static inline int close_adapter(int fd, struct d3dkmthandle adapter) {
   struct d3dkmt_closeadapter c = {adapter};
   return GPUP_CALL(fd, CLOSEADAPTER, &c);
}
static inline int gpup_identify(int fd, struct gpup_identity *id) {
   struct gpup_info caps = {0};
   *id = (struct gpup_identity){0};
   if (ioctl(fd, DRM_IOCTL_GPUP_INFO, &caps) || caps.abi != GPUP_ABI ||
       (caps.flags & GPUP_CAP_REQUIRED) != GPUP_CAP_REQUIRED) {
      errno = EOPNOTSUPP;
      return -1;
   }
   struct d3dkmt_adapterinfo a[16] = {0};
   struct d3dkmt_enumadapters3 list = {.adapter_count = 16, .adapters = (uintptr_t)a};
   if (GPUP_CALL(fd, ENUMADAPTERS3, &list) < 0) return -1;
   if (list.adapter_count == 1 && a[0].adapter_handle.v) {
      uint32_t ids[7] = {0};
      struct d3dkmt_queryadapterinfo q = {
         .adapter = a[0].adapter_handle, .type = 31,
         .private_data = (uintptr_t)ids, .private_data_size = sizeof ids};
      if (GPUP_CALL(fd, QUERYADAPTERINFO, &q) >= 0) {
         *id = (struct gpup_identity){a[0].adapter_handle, ids[1], ids[2], caps.flags};
         return 0;
      }
   }
   for (unsigned i = 0; i < list.adapter_count && i < 16; i++)
      if (a[i].adapter_handle.v) close_adapter(fd, a[i].adapter_handle);
   errno = ENODEV;
   return -1;
}

static inline int gpup_read_nodes(int fd, struct d3dkmthandle adapter,
                                  struct gpup_metadata nodes[GPUP_NODE_LIMIT]) {
   for (unsigned i = 0; i < GPUP_NODE_LIMIT; ++i) {
      if (read_node(fd, adapter, i, &nodes[i]) < 0) {
         nodes[i] = (struct gpup_metadata){0};
         if (errno != EINVAL && errno != ENOENT && errno != EOPNOTSUPP) return -1;
      }
   }
   return 0;
}

static inline bool gpup_kernel_matches(const struct gpup_backend *hw, uint32_t flags) {
   // Previous ABI v1 modules can only admit the original device.
   return hw && (hw->device == GPUP_VALIDATED_DEVICE || (flags & GPUP_CAP_XE_ROUTES));
}

static const struct gpup_backend *open_backend(int fd, struct d3dkmthandle *adapter) {
   struct gpup_identity id;
   if (gpup_identify(fd, &id)) return NULL;
   const struct gpup_backend *hw = gpup_lookup(id.vendor, id.device);
   if (hw && !gpup_kernel_matches(hw, id.flags)) {
      fprintf(stderr, "gpup: %04x:%04x requires kernel Xe routing support\n",id.vendor,id.device);
      hw = NULL;
   }
   if (hw && adapter) *adapter = id.adapter;
   else if (close_adapter(fd, id.adapter) < 0) return NULL;
   if (!hw) errno = EOPNOTSUPP;
   return hw;
}

// Resolve one immutable host snapshot at device creation, including on
// the reference desktop. No metadata queries on the submission path.
static inline int discover_routes(struct gpu *g) {
   struct gpup_metadata nodes[GPUP_NODE_LIMIT];
   return gpup_read_nodes(g->fd, g->adapter, nodes) ||
          !gpup_resolve(g->hw, nodes, &g->routes) ? -1 : 0;
}

static int create_queue(struct gpu *g, enum gpup_engine purpose,
                        struct d3dkmthandle *out, unsigned *ordinal) {
   for (unsigned i = 0; ; i++) {
      const struct gpup_route *r = gpup_route_at(&g->routes, purpose, i);
      if (!r) return -1;
      struct gpup_metadata m;
      if (read_node(g->fd, g->adapter, r->ordinal, &m) < 0 || !gpup_matches(r, &m))
         continue;
      struct gpup_record data;
      uint32_t hwid = 0;
      enum gpup_engine role = r->type == GPUP_NODE_RENDER ? GPUP_RENDER : purpose;
      unsigned size = g->hw->context(&data, role, getpid(), &hwid);
      if (!size || size > sizeof data.bytes) return -1;
      struct d3dkmt_createcontextvirtual c = {
         .device = g->dev, .node_ordinal = r->ordinal,
         .priv_drv_data = (uintptr_t)data.bytes, .priv_drv_data_size = size};
      if (GPUP_CALL(g->fd, CREATECONTEXTVIRTUAL, &c) < 0 || !c.context.v) continue;
      if (out == &g->context) g->role = role;
      *out = c.context;
      *ordinal = r->ordinal;
      return 0;
   }
}

// Native heaps, imported PRIME frames and Mesa BOs all use the same WDDM
// mapping and residency sequence. A partial allocation remains caller-owned.
static inline int map_resident(struct gpu *g, struct d3dkmthandle allocation,
                               uint64_t addr, uint64_t size) {
   struct d3dddi_mapgpuvirtualaddress map = {
      .paging_queue = g->queue, .base_address = addr, .allocation = allocation,
      .size_in_pages = size / 4096, .protection.write = 1};
   if (GPUP_CALL(g->fd, MAPGPUVIRTUALADDRESS, &map) < 0 || map.virtual_address != addr ||
       !wait_for(g->ready, map.paging_fence_value)) return -1;
   struct d3dddi_makeresident mr = {.paging_queue = g->queue,
      .alloc_count = 1, .allocation_list = (uintptr_t)&allocation};
   return GPUP_CALL(g->fd, MAKERESIDENT, &mr) < 0 ||
          !wait_for(g->ready, mr.paging_fence_value) ? -1 : 0;
}

static inline int bind_gem(struct gpu *g, uint32_t handle, uint64_t addr,
                           uint64_t size, struct d3dkmthandle *out) {
   if (!handle || (addr & (UNIT - 1)) || (size & 4095) ||
       size > GPUP_LARGE_GEM_SIZE || !gpup_range(g->hw, addr, size)) return -1;
   struct d3dkmt_createstandardallocation heap = {
      .type = _D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP, .existing_heap_data.size = size};
   struct d3dddi_allocationinfo2 ai = {.sysmem = addr};
   struct d3dkmt_createallocation ca = {.device = g->dev, .standard_allocation = (uintptr_t)&heap,
      .alloc_count = 1, .allocation_info = (uintptr_t)&ai,
      .flags = {.standard_allocation = 1, .existing_sysmem = 1}};
   struct gpup_bind bind = {.abi = GPUP_ABI, .handle = handle, .size = sizeof ca,
                            .payload = (uintptr_t)&ca};
   if (ioctl(g->fd, DRM_IOCTL_GPUP_BIND, &bind) < 0) return -1;
   *out = ai.allocation;
   return 0;
}

static int init_queue(struct gpu *g, int render_fd, uint32_t span, enum gpup_engine purpose,
                      struct device_group *group) {
   if ((unsigned)purpose >= GPUP_ENGINE_COUNT || !span || span % UNIT) return -1;
   g->purpose = purpose;
   struct gpup_info info = {0};
#define GPUP_REQUIRE(name, id) | (1ull << (id))
   // Optional operations must never prevent older DRM modules from opening.
   const uint64_t diagnostics = 1ull << GPUP_OP_GETDEVICESTATE;
   const uint64_t gpu_wait = 1ull << GPUP_OP_WAITFORSYNCHRONIZATIONOBJECTFROMGPU;
   const uint64_t priorities = (1ull << GPUP_OP_SETCONTEXTSCHEDULINGPRIORITY) |
                               (1ull << GPUP_OP_GETCONTEXTSCHEDULINGPRIORITY);
   const uint64_t required = (0 GPUP_OPS(GPUP_REQUIRE)) & ~(diagnostics | gpu_wait | priorities);
#undef GPUP_REQUIRE
   if (ioctl(render_fd, DRM_IOCTL_GPUP_INFO, &info) != 0 || info.abi != GPUP_ABI ||
       (info.flags & GPUP_CAP_REQUIRED) != GPUP_CAP_REQUIRED || (info.operations & required) != required)
      return -1;
   g->can_query_state = !!(info.operations & diagnostics);
   g->can_wait_gpu = !!(info.operations & gpu_wait);
   int fd = g->fd = fcntl(render_fd, F_DUPFD_CLOEXEC, 0);
   if (fd < 0)
      return -1;
   if (group && group->refs) {
      g->adapter=group->adapter;
      g->dev=group->dev;
      g->hw=group->hw;
      g->routes=group->routes;
   } else {
      g->hw = open_backend(fd, &g->adapter);
      if (!g->hw || discover_routes(g)) goto fail;
      struct d3dkmt_createdevice dev = {.adapter = g->adapter};
      DX(CREATEDEVICE, dev);
      g->dev = dev.device;
      if (group) *group=(struct device_group){
         .adapter=g->adapter, .dev=g->dev, .hw=g->hw, .routes=g->routes,
      };
   }
   g->group=group;
   if (group) {
      group->refs++;
      g->timeline = ++group->next_timeline;
   }
   if (create_queue(g, purpose, &g->context, &g->node)) goto fail;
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
   if (!gpup_range(g->hw, (uintptr_t)g->mem, span))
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
   if (map_resident(g, g->alloc, (uintptr_t)g->mem, span)) goto fail;
   fprintf(stderr, "native-video device=%04x:%04x node=%u heap=%u\n",
           g->hw->vendor, g->hw->device, g->node, span);
   return 0;
fail:
   shutdown_hw(g);
   return -1;
}

static inline int init_hw(struct gpu *g, int render_fd, uint32_t span, enum gpup_engine purpose) {
   return init_queue(g,render_fd,span,purpose,NULL);
}

// Both Mesa and the native builders submit to the context they created.
// Mesa supplies the flush itself and waits synchronously outside this helper.
static inline int submit_batch(struct gpu *g, struct d3dkmthandle ctx, enum gpup_engine role,
                               uint64_t addr, unsigned bytes, uint64_t value) {
   struct gpup_record data;
   unsigned size = g->hw->header(&data, role,
      g->fence.info.monitored_fence.fence_gpu_virtual_address, value);
   if (!size || size > sizeof data.bytes || !ctx.v || !bytes) return -1;
   struct d3dkmt_submitcommand submit = {
      .command_buffer = addr, .command_length = bytes,
      .broadcast_context_count = 1, .broadcast_context = {ctx},
      .priv_drv_data = (uintptr_t)data.bytes, .priv_drv_data_size = size};
   __sync_synchronize();
   return GPUP_CALL(g->fd, SUBMITCOMMAND, &submit);
}

// The producer has already submitted this value. Only queue waits inside
// one WDDM device. The caller retains both contexts until retirement.
static inline int queue_wait(struct gpu *consumer, const struct gpu *producer,
                             uint64_t value) {
   if (!consumer->can_wait_gpu || !consumer->group || consumer->group != producer->group ||
       consumer == producer || consumer->failed || producer->failed || !producer->pending ||
       !consumer->context.v || !producer->fence.sync_object.v || value <= producer->done ||
       value == UINT64_MAX)
      return -1;
   // Context order makes an earlier wait cover this dependency. Keep
   // the consumer job linked so completion still validates the producer.
   if (producer->timeline && consumer->waited_timeline == producer->timeline &&
       value <= consumer->waited_value) {
      consumer->waits_reused++;
      return 0;
   }
   struct d3dkmt_waitforsynchronizationobjectfromgpu wait = {
      .context = consumer->context, .object_count = 1,
      .objects = (uintptr_t)&producer->fence.sync_object,
      .monitored_fence_values = (uintptr_t)&value,
   };
   int rc = GPUP_CALL(consumer->fd, WAITFORSYNCHRONIZATIONOBJECTFROMGPU, &wait);
   if (!rc) {
      consumer->waited_timeline = producer->timeline;
      consumer->waited_value = value;
   }
   return rc;
}

static inline unsigned marker_offset(const struct gpu *g) {
   return g->purpose == GPUP_RENDER ? 4096 : g->extended_decode ? UNIT - 64 : VIDEO_MARKER;
}

// Slots share a single ordered context and timeline. Each live slot
// owns its batch, marker and CPU-written data until that value retires.
static int submit_slot(struct gpu *g, unsigned words, enum gpup_engine purpose,
                       unsigned offset, unsigned ahead) {
   bool blt = purpose == GPUP_COPY && g->purpose == GPUP_RENDER;
   if (offset % UNIT || offset >= g->span ||
       (ahead && purpose != GPUP_DECODE && purpose != GPUP_ENCODE && !((purpose == GPUP_RENDER || purpose == GPUP_COMPUTE) && ahead == 1)) ||
       g->failed || g->pending != !!ahead || (!blt && g->purpose != purpose) || (blt && !g->blt.v))
      return -1;
   if (words > (g->purpose == GPUP_RENDER ? 1000 : marker_offset(g)/4 - 16)) return -1;
   unsigned node = blt ? g->blt_node : g->node;
   uint64_t value = g->done + ahead + 1;
   uint8_t *batch = g->mem + offset;
   enum gpup_engine role = blt ? GPUP_COPY : g->role;
   unsigned bytes = g->hw->finish(batch, words, role, marker_offset(g), value);
   if (!bytes || bytes >= marker_offset(g)) return -1;
   if (submit_batch(g, blt ? g->blt : g->context, role,
                    (uintptr_t)batch, bytes, value) < 0) {
      perror("submit");
      return fail_hw(g);
   }
   g->pending_node = node;
   g->pending = true;
   return 0;
}

static int submit_on(struct gpu *g, unsigned words, enum gpup_engine purpose) {
   return submit_slot(g, words, purpose, 0, 0);
}

static int submit_hw(struct gpu *g, unsigned words) {
   return submit_on(g, words, g->purpose);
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
static int complete_slot(struct gpu *g, unsigned offset, bool more) {
   if (!g->pending || g->failed || offset % UNIT || offset >= g->span)
      return -1;
   uint64_t value = g->done + 1;
   if (!wait_for(g->fence.info.monitored_fence.fence_cpu_virtual_address, value)) {
      __u64 seen = __atomic_load_n(g->fence.info.monitored_fence.fence_cpu_virtual_address, __ATOMIC_ACQUIRE);
      fprintf(stderr, "native-video fence %s node=%u expected=%llu observed=%llu\n",
              seen == UINT64_MAX ? "removed" : "timeout", g->pending_node,
              (unsigned long long)value, seen);
      report_device_state(g);
      if (g->fd >= 0) (void)ioctl(g->fd, DRM_IOCTL_GPUP_RETIRE);
      return fail_hw(g);
   }
   __sync_synchronize();
   volatile uint32_t *r = (void *)(g->mem + offset + marker_offset(g));
   g->pending = more;
   if (!g->hw->completed(r, value)) {
      fprintf(stderr, "native-video marker mismatch node=%u expected=%u observed=%u\n",
              g->pending_node, (unsigned)value, r[0]);
      return fail_hw(g);
   }
   g->done = value;
   return 0;
}

static int complete_hw(struct gpu *g) {
   return complete_slot(g, 0, false);
}

static int run_hw(struct gpu *g, unsigned words) {
   return submit_hw(g, words) ? -1 : complete_hw(g);
}
