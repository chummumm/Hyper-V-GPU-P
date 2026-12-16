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

// The producer may close its VA context while a consumer still owns an
// AVFrame. Only unbind the producer's GPU address here. The surface owns
// the PRIME fd and size until vaDestroySurfaces.
static int unbind_frame(struct gpu *g, struct gpup_frame *f) {
   if (!f->size)
      return 0;
   int rc = 0;
   if (f->alloc.v && !g)
      rc = -1;
   else if (f->alloc.v) {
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
   f->alloc.v = 0;
   f->reservation = MAP_FAILED;
   f->addr = 0;
   return rc;
}

static int release_frame(struct gpu *g, struct gpup_frame *f) {
   if (!f->size)
      return 0;
   int rc = unbind_frame(g, f);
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

// Each 3D or encoder context has its own GPU address space. Keep one
// open PRIME fd per cached binding so the identity cannot be recycled.
#include <sys/stat.h>
enum { CACHE_SLOTS = 8 };
struct imported {
   struct gpup_frame frame;
   dev_t device;
   ino_t inode;
   uint64_t used;
};
struct import_cache {
   struct imported images[MAX_SURFACES];
   unsigned limit;
   uint64_t imports, reuse, evictions;
   uint64_t serial;
};

static struct gpup_frame *get_image(struct gpu *g, struct import_cache *ctx, int prime, uint32_t size) {
   struct stat st;
   if (g->pending || g->failed || prime < 0 || fstat(prime, &st) || st.st_size != size)
      return NULL;
   struct imported *slot = &ctx->images[0];
   for (unsigned i = 0; i < ctx->limit; i++) {
      struct imported *image = &ctx->images[i];
      if (image->frame.size && image->device == st.st_dev && image->inode == st.st_ino) {
         if (image->frame.size != size)
            return NULL;
         image->used = ++ctx->serial;
         ctx->reuse++;
         return &image->frame;
      }
      if (image->used < slot->used)
         slot = image;
   }
   struct gpup_frame fresh = {0};
   if (acquire_frame(g, &fresh, size, prime))
      return NULL;
   if (slot->frame.size) {
      if (release_frame(g, &slot->frame)) {
         release_frame(g, &fresh);
         return NULL;
      }
      ctx->evictions++;
   }
   *slot = (struct imported){.frame = fresh, .device = st.st_dev, .inode = st.st_ino,
                             .used = ++ctx->serial};
   ctx->imports++;
   return &slot->frame;
}
static int clear_imports(struct gpu *g, struct import_cache *ctx) {
   int rc = 0;
   for (unsigned i = 0; i < ctx->limit; i++)
      rc |= release_frame(g, &ctx->images[i].frame);
   return rc;
}

// Rebind an existing exported buffer without changing its DMA-BUF identity.
static inline int bind_picture(struct gpu *gpu, struct gpup_frame *f, unsigned bytes, int fd) {
   if (!f->size) return acquire_frame(gpu,f,bytes,fd);
   if (f->size!=bytes) return -1;
   if (f->alloc.v) return 0;
   struct gpup_frame next={0};
   if (acquire_frame(gpu,&next,bytes,f->prime)) return -1;
   close(f->prime);
   *f=next;
   return 0;
}
