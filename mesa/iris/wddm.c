// SPDX-License-Identifier: MIT
#include "wddm.h"
#include "device.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <xf86drm.h>
bool gpup_drm_fd(int fd)
{
   drmVersionPtr v = drmGetVersion(fd);
   bool match = v && v->name && !strcmp(v->name, "gpup");
   if (v)
      drmFreeVersion(v);
   return match;
}
const struct gpup_intel_info *gpup_intel_device(int fd)
{
   const struct gpup_backend *hw = open_backend(fd, NULL);
   return hw ? hw->intel : NULL;
}
struct gpu *gpup_open_device(int fd)
{
   struct gpu *g = calloc(1, sizeof(*g));
   if (!g || init_hw(g, fd, UNIT, GPUP_RENDER)) {
      free(g);
      return NULL;
   }
   if (!g->hw->intel) {
      gpup_close_device(g);
      return NULL;
   }
   return g;
}
void gpup_close_device(struct gpu *g)
{
   if (g) {
      shutdown_hw(g);
      free(g);
   }
}
// Iris and ANV use a single deterministic route for each queue class.
static const struct gpup_route *mesa_route(struct gpu *g, enum gpup_engine purpose)
{
   if (!g || g->failed || (purpose != GPUP_RENDER && purpose != GPUP_COPY) ||
       gpup_route_at(&g->routes, purpose, 1)) return NULL;
   return gpup_route_at(&g->routes, purpose, 0);
}
uint32_t gpup_new_queue(struct gpu *g, enum gpup_engine purpose)
{
   struct d3dkmthandle queue = {0};
   unsigned ordinal;
   if (!mesa_route(g, purpose) || create_queue(g, purpose, &queue, &ordinal))
      return 0;
   return queue.v;
}
void gpup_drop_queue(struct gpu *g, uint32_t id)
{
   struct d3dkmthandle queue = {.v = id};
   if (g && drop_context(g, &queue))
      g->failed = true;
}
uint32_t gpup_create_bo(int fd, uint64_t size)
{
   if (!size || size > DXGDRM_MAX_SIZE)
      return 0;
   struct dxgdrm_create op = {.size = (size + UNIT - 1) & ~(uint64_t)(UNIT - 1)};
   return ioctl(fd, DRM_IOCTL_DXGDRM_CREATE, &op) ? 0 : op.handle;
}
void *gpup_map_bo(int fd, uint32_t handle, uint64_t size)
{
   struct drm_prime_handle ph = {.handle = handle, .flags = DRM_CLOEXEC | DRM_RDWR};
   if (ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph))
      return NULL;
   void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, ph.fd, 0);
   close(ph.fd);
   return ptr == MAP_FAILED ? NULL : ptr;
}
int gpup_release_bo(struct gpu *g, uint32_t *alloc)
{
   if (!*alloc)
      return 0;
   struct d3dkmthandle a = {.v = *alloc};
   struct d3dkmt_destroyallocation2 del = {.device = g->dev,
                                           .allocations = (uintptr_t)&a,
                                           .alloc_count = 1,
                                           .flags.synchronous_destroy = 1};
   if (GPUP_CALL(g->fd, DESTROYALLOCATION2, &del) < 0) {
      g->failed = true;
      return -1;
   }
   *alloc = 0;
   return 0;
}
bool gpup_device_lost(struct gpu *g)
{
   struct gpup_health state = {0};
   return !g || ioctl(g->fd, DRM_IOCTL_GPUP_HEALTH, &state) || state.error;
}

int gpup_bind_bo(struct gpu *g, uint32_t handle, uint64_t addr, uint64_t size, uint32_t *alloc)
{
   if (!g || g->failed) return -EIO;
   if (*alloc || !size || size > DXGDRM_MAX_SIZE) return -EINVAL;
   size = (size + UNIT - 1) & ~(uint64_t)(UNIT - 1);
   struct d3dkmthandle a = {0};
   errno = 0;
   if (bind_gem(g, handle, addr, size, &a)) return errno ? -errno : -EINVAL;
   *alloc = a.v;
   errno = 0;
   if (!map_resident(g, a, addr, size)) return 0;
   int err = errno ? -errno : -EIO;
   if (gpup_release_bo(g, alloc) || gpup_device_lost(g)) return -EIO;
   return err;
}

// Caller serializes the device fence across queues. The batch contains its own
// flush and MI_BATCH_BUFFER_END. WDDM signals completion on the monitored fence.
int gpup_run_batch(struct gpu *g, uint32_t ctx, enum gpup_engine purpose,
                   uint64_t address, uint32_t bytes)
{
   const struct gpup_route *route = mesa_route(g, purpose);
   if (!route || !ctx || !address || (address & 7) || !bytes || (bytes & 7)) return -EIO;
   unsigned node = route->ordinal;
   uint64_t value = g->done + 1;
   struct d3dkmthandle handle = {.v = ctx};
   int submitted = submit_batch(g, handle, purpose, address, bytes, value);
   if (submitted < 0 ||
       !wait_for(g->fence.info.monitored_fence.fence_cpu_virtual_address, value)) {
      fprintf(stderr, "gpup batch failed node=%u bytes=%u errno=%d\n", node, bytes, errno);
      fprintf(stderr, "fence want=%llu seen=%llu\n", (unsigned long long)value,
              (unsigned long long)*g->fence.info.monitored_fence.fence_cpu_virtual_address);
      report_device_state(g);
      if (submitted >= 0) (void)ioctl(g->fd, DRM_IOCTL_GPUP_RETIRE);
      g->failed = true;
      return -EIO;
   }
   __sync_synchronize();
   g->done = value;
   if (getenv("GPUP_TRACE_GL") && (value < 5 || !(value & 127)))
      fprintf(stderr, "gpup render completed=%llu node=%u bytes=%u\n",
              (unsigned long long)value, node, bytes);
   return 0;
}
