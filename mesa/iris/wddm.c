// SPDX-License-Identifier: MIT
#include "wddm.h"
#include "render-client.h"
#include "device.h"
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <xf86drm.h>
bool gpup_drm_fd(int fd)
{
   drmVersionPtr v = drmGetVersion(fd);
   bool match = v && v->name && !strcmp(v->name, "accelp");
   if (v)
      drmFreeVersion(v);
   return match;
}
/* WDDM addresses belong to the DRM file. Each logical Vulkan device
 * needs its own file, including siblings on one physical device. A
 * render handle can create independent peers without a pathname. Only
 * pre-0.6 modules need the path and single-client fallback below. */
static pthread_mutex_t fallback_lock = PTHREAD_MUTEX_INITIALIZER;
static int fallback_fd = -1;

int gpup_vk_open(int parent, const char *path)
{
   bool legacy;
   int peer = gpup_render_peer(parent, &legacy);
   if (!legacy)
      return peer;
   /* In a mixed GL/Vulkan process the loader can deliver the Iris fd
    * before enumerating DRM nodes. Resolve its node by device number. */
   char node[64];
   struct stat st;
   if ((!path || !*path) && !fstat(parent, &st) && S_ISCHR(st.st_mode)) {
      snprintf(node, sizeof(node), "/dev/dri/renderD%u", minor(st.st_rdev));
      path = node;
   }
   if (path && *path) {
      int fd = open(path, O_RDWR | O_CLOEXEC);
      if (fd >= 0) {
         struct stat a, b;
         if (!fstat(parent, &a) && !fstat(fd, &b) && S_ISCHR(b.st_mode) &&
             a.st_rdev == b.st_rdev && gpup_drm_fd(fd))
            return fd;
         close(fd);
         errno = ENODEV;
         return -1;
      }
      if (errno != EACCES && errno != EPERM && errno != ENOENT)
         return -1;
   }
   int fd = -1;
   pthread_mutex_lock(&fallback_lock);
   if (fallback_fd < 0)
      fallback_fd = fd = fcntl(parent, F_DUPFD_CLOEXEC, 0);
   else
      errno = EBUSY;
   pthread_mutex_unlock(&fallback_lock);
   return fd;
}

void gpup_vk_close(int fd)
{
   pthread_mutex_lock(&fallback_lock);
   if (fallback_fd == fd)
      fallback_fd = -1;
   pthread_mutex_unlock(&fallback_lock);
   close(fd);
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
/* Map Vulkan LOW to the first level below the WDDM default. Require a
 * read-back for the actual queue, even on a successful capability probe. */
static bool context_priority(struct gpu *g, uint32_t id, int priority)
{
   struct d3dkmt_setcontextschedulingpriority set = {
      .context = {.v = id}, .priority = priority,
   };
   struct d3dkmt_getcontextschedulingpriority get = {.context = {.v = id}};
   return !GPUP_CALL(g->fd, SETCONTEXTSCHEDULINGPRIORITY, &set) &&
          !GPUP_CALL(g->fd, GETCONTEXTSCHEDULINGPRIORITY, &get) &&
          get.priority == priority;
}

bool gpup_low_priority(struct gpu *g, uint32_t id)
{
   return context_priority(g, id, -1);
}

bool gpup_has_low_priority(int fd)
{
   struct gpup_info info = {0};
   const uint64_t mask = (1ull << GPUP_OP_SETCONTEXTSCHEDULINGPRIORITY) |
                         (1ull << GPUP_OP_GETCONTEXTSCHEDULINGPRIORITY);
   if (ioctl(fd, DRM_IOCTL_GPUP_INFO, &info) || info.abi != GPUP_ABI ||
       (info.operations & mask) != mask)
      return false;

   /* No command, allocation or fence is needed for this probe. */
   struct gpu g = {.fd = fcntl(fd, F_DUPFD_CLOEXEC, 0)};
   if (g.fd < 0)
      return false;
   bool ok = false;
   g.hw = open_backend(g.fd, &g.adapter);
   struct d3dkmt_createdevice dev = {.adapter = g.adapter};
   if (g.hw && !discover_routes(&g) && !GPUP_CALL(g.fd, CREATEDEVICE, &dev)) {
      g.dev = dev.device;
      if (!create_queue(&g, GPUP_RENDER, &g.context, &g.node))
         ok = gpup_low_priority(&g, g.context.v) && context_priority(&g, g.context.v, 0);
   }
   return !shutdown_hw(&g) && ok;
}

uint64_t gpup_max_bo_size(int fd)
{
   struct gpup_info info = {0};
   return !ioctl(fd, DRM_IOCTL_GPUP_INFO, &info) && info.abi == GPUP_ABI &&
          (info.flags & GPUP_CAP_LARGE_GEM) ? GPUP_LARGE_GEM_SIZE : DXGDRM_MAX_SIZE;
}
uint32_t gpup_create_bo(int fd, uint64_t size)
{
   if (!size || size > GPUP_LARGE_GEM_SIZE)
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
   if (*alloc || !size || size > GPUP_LARGE_GEM_SIZE) return -EINVAL;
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
