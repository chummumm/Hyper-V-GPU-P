// SPDX-License-Identifier: MIT
#pragma once
#include <sys/mman.h>
#include <linux/dma-buf.h>

// PRIME is the public handle. The GPU address is local to this device.
// The address reservation is PROT_NONE: there is no CPU mapping of the
// pixels until an application explicitly requests a download.
struct gpup_frame {
   struct d3dkmthandle alloc;
   void *reservation;
   uintptr_t addr;
   uint32_t size;
   int prime;
};

static int release_frame(struct gpu *g, struct gpup_frame *f) {
   if (!f->size)
      return 0;
   int rc = 0;
   if (f->alloc.v) {
      struct d3dkmt_destroyallocation2 del = {.device = g->dev,
                                              .allocations = (uintptr_t)&f->alloc,
                                              .alloc_count = 1,
                                              .flags.synchronous_destroy = 1};
      if (GPUP_CALL(g->fd, DESTROYALLOCATION2, &del) < 0) {
         rc = -1;
         g->failed = true;
      }
   }
   if (f->reservation != MAP_FAILED)
      munmap(f->reservation, f->size + UNIT);
   if (f->prime >= 0)
      close(f->prime);
   *f = (struct gpup_frame){0};
   return rc;
}

// Pass -1 for a new object. Imports use a dedicated DRM file with no
// previous import of this dma-buf (PRIME may reuse handles per file).
static int acquire_frame(struct gpu *g, struct gpup_frame *f, unsigned size, int import_fd) {
   if (f->size || !size || size % UNIT || size > DXGDRM_MAX_SIZE || g->failed)
      return -1;
   struct drm_gem_close drop = {0};
   struct drm_prime_handle prime = {0};
   *f = (struct gpup_frame){.size = size, .prime = -1, .reservation = MAP_FAILED};
   if (import_fd < 0) {
      struct dxgdrm_create create = {.size = size};
      if (ioctl(g->fd, DRM_IOCTL_DXGDRM_CREATE, &create))
         goto fail;
      drop.handle = prime.handle = create.handle;
      prime.flags = DRM_CLOEXEC | DRM_RDWR;
      if (ioctl(g->fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime))
         goto fail;
      f->prime = prime.fd;
   } else {
      f->prime = prime.fd = fcntl(import_fd, F_DUPFD_CLOEXEC, 0);
      if (prime.fd < 0 || ioctl(g->fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime))
         goto fail;
      drop.handle = prime.handle;
   }
   f->reservation = mmap(NULL, size + UNIT, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (f->reservation == MAP_FAILED)
      goto fail;
   f->addr = ((uintptr_t)f->reservation + UNIT - 1) & ~(uintptr_t)(UNIT - 1);
   if (!f->addr || f->addr > (1ull << 47) - size)
      goto fail;
   struct d3dkmt_createstandardallocation heap = {.type = _D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP,
                                                  .existing_heap_data.size = size};
   struct d3dddi_allocationinfo2 ai = {.sysmem = f->addr};
   struct d3dkmt_createallocation ca = {.device = g->dev,
                                        .standard_allocation = (uintptr_t)&heap,
                                        .alloc_count = 1,
                                        .allocation_info = (uintptr_t)&ai,
                                        .flags = {.standard_allocation = 1, .existing_sysmem = 1}};
   struct gpup_bind bind = {.abi = GPUP_ABI, .handle = prime.handle,
                            .size = sizeof ca, .payload = (uintptr_t)&ca};
   if (ioctl(g->fd, DRM_IOCTL_GPUP_BIND, &bind) < 0)
      goto fail;
   f->alloc = ai.allocation;
   if (ioctl(g->fd, DRM_IOCTL_GEM_CLOSE, &drop))
      goto fail;
   drop.handle = 0;
   struct d3dddi_mapgpuvirtualaddress map = {.paging_queue = g->queue,
                                             .base_address = f->addr,
                                             .allocation = f->alloc,
                                             .size_in_pages = size / 4096,
                                             .protection.write = 1};
   if (GPUP_CALL(g->fd, MAPGPUVIRTUALADDRESS, &map) < 0 || map.virtual_address != f->addr ||
       !wait_for(g->ready, map.paging_fence_value))
      goto fail;
   struct d3dddi_makeresident mr = {.paging_queue = g->queue, .alloc_count = 1,
                                    .allocation_list = (uintptr_t)&f->alloc};
   if (GPUP_CALL(g->fd, MAKERESIDENT, &mr) < 0 || !wait_for(g->ready, mr.paging_fence_value))
      goto fail;
   return 0;
fail:
   if (drop.handle)
      ioctl(g->fd, DRM_IOCTL_GEM_CLOSE, &drop);
   release_frame(g, f);
   return -1;
}
