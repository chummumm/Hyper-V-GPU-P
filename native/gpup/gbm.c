// SPDX-License-Identifier: MIT
// GBM media buffers only. Preserve PRIME identity across decoder, compositor
// and compute imports. Tiled storage is never exposed as a linear CPU mapping.
#include <gbm/main/gbm_backend_abi.h>
#include <drm_fourcc.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#define LOG(...) do { if (getenv("GPUP_TRACE_GBM")) fprintf(stderr, "gbm-gpup " __VA_ARGS__); } while (0)
#include <string.h>
#include <unistd.h>
#include "gpup_drm.h"
#include "media_layout.h"

struct media_device {
   struct gbm_device base;
   pthread_mutex_t lock;
   struct media_bo *head;
   uint64_t native_modifier;
};
struct media_bo {
   struct gbm_bo base;
   struct media_bo *next;
   int fd;
   unsigned uv;
   uint64_t modifier;
   size_t size;
};

static bool rgb(uint32_t f) {
   return f==DRM_FORMAT_ABGR8888 || f==DRM_FORMAT_XBGR8888 ||
          f==DRM_FORMAT_ARGB8888 || f==DRM_FORMAT_XRGB8888;
}
static unsigned pixel(uint32_t f) {
   return rgb(f) ? 4 : f==DRM_FORMAT_NV12 ? 1 : f==DRM_FORMAT_P010 ? 2 : 0;
}
static int supported(struct gbm_device *g, uint32_t format, uint32_t usage) {
   LOG("support %08x %x\n",format,usage);
   unsigned allowed=GBM_BO_USE_LINEAR | GBM_BO_USE_SCANOUT;
   if (rgb(format)) allowed|=GBM_BO_USE_RENDERING;
   return pixel(format) && !(usage & ~allowed);
}
static int planes(struct gbm_device *g, uint32_t f, uint64_t mod) {
   if (rgb(f)) return mod==DRM_FORMAT_MOD_LINEAR;
   return pixel(f) && (mod==DRM_FORMAT_MOD_LINEAR || mod==((struct media_device *)g)->native_modifier) ? 2 : 0;
}
static void drop(int fd, uint32_t handle) {
   struct drm_gem_close close_bo={.handle=handle};
   ioctl(fd,DRM_IOCTL_GEM_CLOSE,&close_bo);
}

// PRIME reuses one GEM handle per DRM file. Close the handle exactly once,
// even if the same image was imported through several dup'ed descriptors.
static void destroy(struct gbm_bo *b) {
   struct media_device *dev=(void *)b->gbm;
   struct media_bo *bo=(void *)b;
   pthread_mutex_lock(&dev->lock);
   struct media_bo **p=&dev->head;
   while (*p && *p!=bo) p=&(*p)->next;
   if (*p) *p=bo->next;
   struct media_bo *it=dev->head;
   while (it && it->base.v0.handle.u32!=b->v0.handle.u32) it=it->next;
   if (!it) drop(dev->base.v0.fd,b->v0.handle.u32);
   pthread_mutex_unlock(&dev->lock);
   close(bo->fd);
   free(bo);
}
static struct gbm_bo *wrap(struct gbm_device *g, unsigned w, unsigned h, unsigned fmt,
                           unsigned pitch, unsigned uv, uint64_t mod, int fd, size_t size) {
   if (fd<0) return NULL;
   struct media_bo *bo=calloc(1,sizeof *bo);
   if (!bo) { close(fd); return NULL; }
   struct media_device *d=(void *)g;
   struct drm_prime_handle prime={.fd=fd};
   pthread_mutex_lock(&d->lock);
   if (ioctl(g->v0.fd,DRM_IOCTL_PRIME_FD_TO_HANDLE,&prime)) {
      pthread_mutex_unlock(&d->lock);
      free(bo);
      close(fd);
      return NULL;
   }
   bo->base.gbm=g;
   bo->base.v0=(struct gbm_bo_v0){.width=w,.height=h,.format=fmt,.stride=pitch,.handle.u32=prime.handle};
   bo->modifier=mod;
   bo->fd=fd;
   bo->uv=uv;
   bo->size=size;
   bo->next=d->head;
   d->head=bo;
   pthread_mutex_unlock(&d->lock);
   return &bo->base;
}
static bool dimensions(uint32_t w,uint32_t h) {
   return w && h && w<=3840 && h<=2176;
}
static struct gbm_bo *create(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t fmt,
                             uint32_t use, const uint64_t *mods, unsigned n) {
   LOG("create %08x %ux%u flags=%x mods=%u\n",fmt,w,h,use,n);
   if (!dimensions(w,h) || (!rgb(fmt) && ((w|h)&1)) || !supported(g,fmt,use)) return NULL;
   uint64_t mod=DRM_FORMAT_MOD_LINEAR;
   if (n) {
      if (!mods) return NULL;
      unsigned i=0;
      while (i<n && (!planes(g,fmt,mods[i]) || ((use & GBM_BO_USE_LINEAR) && mods[i]))) i++;
      if (i==n) return NULL;
      mod=mods[i];
   }
   unsigned pitch=(w*pixel(fmt)+127)&~127u;
   unsigned uv=rgb(fmt) ? 0 : pitch*((h+31)&~31u);
   unsigned bytes=rgb(fmt) ? pitch*h : uv+pitch*((h/2+31)&~31u);
   struct dxgdrm_create alloc={.size=(bytes+65535)&~65535u};
   if (ioctl(g->v0.fd,DRM_IOCTL_DXGDRM_CREATE,&alloc)) return NULL;
   struct drm_prime_handle prime={.handle=alloc.handle,.flags=DRM_CLOEXEC|DRM_RDWR};
   int rc=ioctl(g->v0.fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&prime);
   drop(g->v0.fd,alloc.handle);
   return rc ? NULL : wrap(g,w,h,fmt,pitch,uv,mod,prime.fd,alloc.size);
}
static struct gbm_bo *import(struct gbm_device *g, uint32_t type, void *data, uint32_t use) {
   LOG("import %u flags=%x\n", type, use);
   if (type!=GBM_BO_IMPORT_FD_MODIFIER || !data) return NULL;
   const struct gbm_import_fd_modifier_data *p=data;
   unsigned w=p->width,h=p->height,pitch=p->strides[0],uv=p->offsets[1];
   if (rgb(p->format)) {
      struct stat st;
      if (!dimensions(w,h) || !supported(g,p->format,use) || p->modifier ||
          p->num_fds!=1 || p->offsets[0] || (pitch&3) || pitch<w*4 || pitch>32768 ||
          fstat(p->fds[0],&st) || st.st_size<(int64_t)pitch*h ||
          (uint64_t)st.st_size>DXGDRM_MAX_SIZE) return NULL;
      return wrap(g,w,h,p->format,pitch,0,0,fcntl(p->fds[0],F_DUPFD_CLOEXEC,3),st.st_size);
   }
   if (!dimensions(w,h) || ((w|h)&1) || !supported(g,p->format,use) || !planes(g,p->format,p->modifier) ||
       (p->num_fds!=1 && p->num_fds!=2) || p->offsets[0] || p->offsets[1]<0 ||
       p->strides[1]!=p->strides[0] || pitch<w*pixel(p->format) || pitch>8192 ||
       (pitch|uv)&1 || ((use & GBM_BO_USE_LINEAR) && p->modifier)) return NULL;
   struct stat a,b;
   if (fstat(p->fds[0],&a) || a.st_size<=0 || (uint64_t)a.st_size>DXGDRM_MAX_SIZE ||
       (p->num_fds==2 && (fstat(p->fds[1],&b) || a.st_dev!=b.st_dev || a.st_ino!=b.st_ino)))
      return NULL;
   if (p->modifier) {
      if (!gpup_tiled_layout(w,h,pixel(p->format)==2,pitch,uv,a.st_size)) return NULL;
   } else if (uv<h*pitch || (uint64_t)uv+pitch*(h/2)>(uint64_t)a.st_size) return NULL;
   return wrap(g,w,h,p->format,pitch,uv,p->modifier,fcntl(p->fds[0],F_DUPFD_CLOEXEC,3),a.st_size);
}
static int count(struct gbm_bo *b) { return rgb(b->v0.format)?1:2; }
static uint32_t stride(struct gbm_bo *b,int p) { return p>=0 && p<count(b) ? b->v0.stride : 0; }
static uint32_t offset(struct gbm_bo *b,int p) { return p==1 ? ((struct media_bo *)b)->uv : 0; }
static uint64_t modifier(struct gbm_bo *b) { return ((struct media_bo *)b)->modifier; }
static union gbm_bo_handle handle(struct gbm_bo *b,int p) {
   return p>=0 && p<count(b) ? b->v0.handle : (union gbm_bo_handle){.s32=-1};
}
static int dup_fd(struct gbm_bo *b) { return fcntl(((struct media_bo *)b)->fd,F_DUPFD_CLOEXEC,3); }
static int plane_fd(struct gbm_bo *b,int p) { return p>=0 && p<count(b) ? dup_fd(b) : -1; }
struct mapping { void *ptr; struct dma_buf_sync sync; };
static void *map(struct gbm_bo *b,uint32_t x,uint32_t y,uint32_t w,uint32_t h,
                 uint32_t flags,uint32_t *row,void **cookie) {
   struct media_bo *bo=(void *)b;
   if (bo->modifier || !row || !cookie || !w || !h || !flags || (flags&~GBM_BO_TRANSFER_READ_WRITE) ||
       x>=b->v0.width || w>b->v0.width-x || y>=b->v0.height || h>b->v0.height-y) return NULL;
   struct mapping *m=calloc(1,sizeof *m);
   if (!m) return NULL;
   int prot=0;
   if (flags&GBM_BO_TRANSFER_READ) { prot|=PROT_READ; m->sync.flags|=DMA_BUF_SYNC_READ; }
   if (flags&GBM_BO_TRANSFER_WRITE) { prot|=PROT_WRITE; m->sync.flags|=DMA_BUF_SYNC_WRITE; }
   m->ptr=mmap(NULL,bo->size,prot,MAP_SHARED,bo->fd,0);
   if (m->ptr==MAP_FAILED || ioctl(bo->fd,DMA_BUF_IOCTL_SYNC,&m->sync)) {
      if (m->ptr!=MAP_FAILED) munmap(m->ptr,bo->size);
      free(m);
      return NULL;
   }
   *row=b->v0.stride;
   *cookie=m;
   return (char *)m->ptr+y*(*row)+x*pixel(b->v0.format);
}
static void unmap(struct gbm_bo *b,void *cookie) {
   struct media_bo *bo=(void *)b;
   struct mapping *m=cookie;
   m->sync.flags|=DMA_BUF_SYNC_END;
   ioctl(bo->fd,DMA_BUF_IOCTL_SYNC,&m->sync);
   munmap(m->ptr,bo->size);
   free(m);
}
static int no_write(struct gbm_bo *b,const void *data,size_t len) { errno=ENOSYS; return -1; }
static struct gbm_surface *no_surface(struct gbm_device *g,uint32_t w,uint32_t h,uint32_t fmt,
                                      uint32_t flags,const uint64_t *mods,unsigned n) {
   errno=ENOSYS;
   return NULL;
}
static void release(struct gbm_device *g) {
   pthread_mutex_destroy(&((struct media_device *)g)->lock);
   free(g);
}
static struct gbm_device *open_device(int fd,uint32_t version) {
   LOG("open fd=%d abi=%u\n",fd,version);
   char name[16]={0};
   struct drm_version v={.name_len=sizeof name-1,.name=name};
   struct gpup_info info={0};
   if (ioctl(fd,DRM_IOCTL_VERSION,&v) || v.name_len!=sizeof("accelp")-1 || strcmp(name,"accelp") ||
       ioctl(fd,DRM_IOCTL_GPUP_INFO,&info) || info.abi!=GPUP_ABI || (info.flags & GPUP_CAP_REQUIRED) != GPUP_CAP_REQUIRED)
      return NULL;
   struct media_device *d=calloc(1,sizeof *d);
   if (!d) return NULL;
   d->native_modifier = gpup_modifier_for_fd(fd);
   if (d->native_modifier == DRM_FORMAT_MOD_INVALID || pthread_mutex_init(&d->lock,NULL)) { free(d); return NULL; }
   d->base.v0=(struct gbm_device_v0){
      .backend_version=version,.name="accelp",.fd=fd,.destroy=release,.is_format_supported=supported,
      .get_format_modifier_plane_count=planes,.bo_create=create,.bo_import=import,.bo_destroy=destroy,
      .bo_map=map,.bo_unmap=unmap,.bo_write=no_write,.bo_get_fd=dup_fd,.bo_get_planes=count,
      .bo_get_handle=handle,.bo_get_plane_fd=plane_fd,.bo_get_stride=stride,.bo_get_offset=offset,
      .bo_get_modifier=modifier,.surface_create=no_surface
   };
   return &d->base;
}
struct gbm_backend *gbmint_get_backend(const struct gbm_core *core) {
   static struct gbm_backend backend={.v0={.backend_version=GBM_BACKEND_ABI_VERSION,
      .backend_name="accelp",.create_device=open_device}};
   return &backend;
}
