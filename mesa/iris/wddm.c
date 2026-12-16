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
struct gpu *gpup_open_device(int fd)
{
   struct gpu *g = calloc(1, sizeof(*g));
   if (!g || init_hw(g, fd, UNIT, 0)) {
      free(g);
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
uint32_t gpup_new_queue(struct gpu *g, unsigned node)
{
   struct d3dkmthandle queue = {0};
   if (!g || g->failed || create_queue(g, node, &queue))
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
int gpup_bind_bo(struct gpu *g, uint32_t handle, uint64_t addr, uint64_t size, uint32_t *alloc)
{
   if (!g || g->failed || *alloc || !handle || !size || size > DXGDRM_MAX_SIZE || !addr ||
       (addr & (UNIT - 1)) || addr > ((1ull << 47) - size))
      return -1;
   size = (size + UNIT - 1) & ~(uint64_t)(UNIT - 1);
   struct d3dkmt_createstandardallocation heap = {
       .type = _D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP, .existing_heap_data.size = size};
   struct d3dddi_allocationinfo2 ai = {.sysmem = addr};
   struct d3dkmt_createallocation ca = {
       .device = g->dev,
       .standard_allocation = (uintptr_t)&heap,
       .alloc_count = 1,
       .allocation_info = (uintptr_t)&ai,
       .flags = {.standard_allocation = 1, .existing_sysmem = 1}};
   struct gpup_bind bind = {
       .abi = GPUP_ABI, .handle = handle, .size = sizeof ca, .payload = (uintptr_t)&ca};
   if (ioctl(g->fd, DRM_IOCTL_GPUP_BIND, &bind) < 0) {
      perror("gpup bind");
      return -1;
   }
   *alloc = ai.allocation.v;
   struct d3dddi_mapgpuvirtualaddress map = {.paging_queue = g->queue,
                                             .base_address = addr,
                                             .allocation = ai.allocation,
                                             .size_in_pages = size / 4096,
                                             .protection.write = 1};
   if (GPUP_CALL(g->fd, MAPGPUVIRTUALADDRESS, &map) < 0 || map.virtual_address != addr ||
       !wait_for(g->ready, map.paging_fence_value))
      goto fail;
   struct d3dddi_makeresident mr = {.paging_queue = g->queue,
                                    .alloc_count = 1,
                                    .allocation_list = (uintptr_t)&ai.allocation};
   if (GPUP_CALL(g->fd, MAKERESIDENT, &mr) < 0 || !wait_for(g->ready, mr.paging_fence_value))
      goto fail;
   return 0;
fail:
   fprintf(stderr, "gpup mapping failed errno=%d size=%llu\n", errno, (unsigned long long)size);
   gpup_release_bo(g, alloc);
   return -1;
}

// Caller serializes the device fence across queues. The batch contains its own
// flush and MI_BATCH_BUFFER_END. WDDM signals completion on the monitored fence.
int gpup_run_batch(struct gpu *g, uint32_t ctx, unsigned node, uint64_t address, uint32_t bytes)
{
   if (!g || g->failed || !ctx || !address || (address & 7) || !bytes || (bytes & 7))
      return -EIO;
   uint64_t value = g->done + 1;
   struct arl_header header;
   arl_pack_header(&header, node, g->fence.info.monitored_fence.fence_gpu_virtual_address,
                   value);
   struct d3dkmt_submitcommand submit = {.command_buffer = address,
                                         .command_length = bytes,
                                         .broadcast_context_count = 1,
                                         .broadcast_context = {{.v = ctx}},
                                         .priv_drv_data = (uintptr_t)&header,
                                         .priv_drv_data_size = sizeof header};
   __sync_synchronize();
   if (GPUP_CALL(g->fd, SUBMITCOMMAND, &submit) < 0 ||
       !wait_for(g->fence.info.monitored_fence.fence_cpu_virtual_address, value)) {
      fprintf(stderr, "gpup batch failed node=%u bytes=%u errno=%d\n", node, bytes, errno);
      fprintf(stderr, "fence want=%llu seen=%llu\n", (unsigned long long)value,
              (unsigned long long)*g->fence.info.monitored_fence.fence_cpu_virtual_address);
      report_device_state(g);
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
