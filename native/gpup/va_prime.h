// SPDX-License-Identifier: MIT
// Import a caller's decode target. PRIME2 carries an explicit modifier.
// Legacy PRIME has no modifier and is always interpreted as linear.
#pragma once
#include "media_layout.h"
#include <limits.h>

static Status prime_target(struct session *s, const void *ptr, unsigned type, unsigned w, unsigned h,
                           const struct video_layout *l, struct va_target *target) {
   int fd;
   unsigned pitch, uv, bytes;
   const unsigned fourcc=l->tenbit ? VA_FOURCC_P010 : VA_FOURCC_NV12;
   bool tiled=false;
   if (type==VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2) {
      const VADRMPRIMESurfaceDescriptor *d=ptr;
      if (d->width!=w || d->height!=h || d->fourcc!=fourcc || d->num_layers!=1 ||
          (d->num_objects!=1 && d->num_objects!=2) || d->layers[0].num_planes!=2 ||
          d->layers[0].drm_format!=(l->tenbit ? DRM_FORMAT_P010 : DRM_FORMAT_NV12) ||
          d->layers[0].object_index[0] || d->layers[0].object_index[1]!=d->num_objects-1 ||
          d->layers[0].offset[0] || d->layers[0].pitch[0]!=d->layers[0].pitch[1])
         return VA_STATUS_ERROR_INVALID_PARAMETER;
      fd=d->objects[0].fd;
      bytes=d->objects[0].size;
      uint64_t mod=d->objects[0].drm_format_modifier;
      if (mod!=DRM_FORMAT_MOD_LINEAR && mod!=gpup_video_modifier(s->hw->family->verx10))
         return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
      tiled=mod==gpup_video_modifier(s->hw->family->verx10);
      if (d->num_objects==2) {
         struct stat a,b;
         if (d->objects[1].size!=bytes || d->objects[1].drm_format_modifier!=mod ||
             fstat(fd,&a) || fstat(d->objects[1].fd,&b) || a.st_dev!=b.st_dev || a.st_ino!=b.st_ino)
            return VA_STATUS_ERROR_INVALID_PARAMETER;
      }
      pitch=d->layers[0].pitch[0];
      uv=d->layers[0].offset[1];
   } else if (type==VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME) {
      const VASurfaceAttribExternalBuffers *d=ptr;
      if (d->width!=w || d->height!=h || d->pixel_format!=fourcc || d->num_planes!=2 ||
          !d->buffers || d->num_buffers!=1 || *d->buffers>INT_MAX || d->flags ||
          d->offsets[0] || d->pitches[0]!=d->pitches[1]) return VA_STATUS_ERROR_INVALID_PARAMETER;
      fd=*d->buffers;
      bytes=d->data_size;
      pitch=d->pitches[0];
      uv=d->offsets[1];
   } else return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;

   // The decoder and VEBOX consume the same padded geometry. Reject
   // ambiguous layouts, duplicate targets and stale descriptors at import.
   struct stat st;
   if (fstat(fd,&st) || st.st_size!=bytes || bytes!=l->size || pitch!=l->pitch || uv!=l->uv ||
       !gpup_tiled_layout(w,h,l->tenbit,pitch,uv,bytes) || (fcntl(fd,F_GETFL)&O_ACCMODE)!=O_RDWR)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
   for (unsigned i=1;i<=MAX_SURFACES;i++) {
      struct stat other;
      int current=s->destinations[i].fd;
      if (current>=0 && !fstat(current,&other) && other.st_dev==st.st_dev && other.st_ino==st.st_ino)
         return VA_STATUS_ERROR_INVALID_PARAMETER;
   }
   int own=fcntl(fd,F_DUPFD_CLOEXEC,3);
   if (own<0) return VA_STATUS_ERROR_ALLOCATION_FAILED;
   *target=(struct va_target){.fd=own,.tiled=tiled,.imported=true};
   return VA_STATUS_SUCCESS;
}

static Status finish_target(V c, unsigned id) {
   SESSION;
   const struct va_target *to=&s->destinations[id];
   if (to->fd<0 || to->tiled) return VA_STATUS_SUCCESS;
   const struct drm_state *drm=c->drm_state;
   struct readback *r=&s->linear_out;
   if (!r->gpu.mem && init_hw(&r->gpu,drm->fd,UNIT,GPUP_PROCESS)) return VA_STATUS_ERROR_OPERATION_FAILED;
   r->cache.limit=MAX_SURFACES;
   const struct video_view *view=&s->views[id];
   const struct video_layout *l=&view->layout;
   struct gpup_frame *a=get_image(&r->gpu,&r->cache,s->frames[id].prime,l->size);
   struct gpup_frame *b=get_image(&r->gpu,&r->cache,to->fd,l->size);
   if (!a || !b || detile(&r->gpu,a->addr,b->addr,view->width,view->height,
                           l->pitch,l->uv/l->pitch,l->tenbit)) return VA_STATUS_ERROR_OPERATION_FAILED;
   return VA_STATUS_SUCCESS;
}
