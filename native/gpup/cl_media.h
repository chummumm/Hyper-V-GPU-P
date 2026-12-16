// SPDX-License-Identifier: MIT
// VA views share the backing until the last plane is released.
static cl_int media_devices(cl_platform_id p, cl_va_api_device_source_intel type, void *display,
                            cl_va_api_device_set_intel set, cl_uint n, cl_device_id *list, cl_uint *count) {
   if (p != &platform) return CL_INVALID_PLATFORM;
   if (type != CL_VA_API_DISPLAY_INTEL ||
       (set != CL_PREFERRED_DEVICES_FOR_VA_API_INTEL && set != CL_ALL_DEVICES_FOR_VA_API_INTEL))
      return CL_INVALID_VALUE;
   if (!gpup_va_context(display)) return CL_INVALID_VA_API_MEDIA_ADAPTER_INTEL;
   return devices(p,CL_DEVICE_TYPE_GPU,n,list,count);
}

static bool media_export(cl_context ctx, VASurfaceID id, VADRMPRIMESurfaceDescriptor *desc, struct stat *st) {
   VADriverContextP c = gpup_va_context(ctx->display);
   if (!c || c->vtable->vaExportSurfaceHandle(c,id,VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,desc)) return false;
   int fd = desc->objects[0].fd;
   unsigned pitch=desc->layers[0].pitch[0], uv=desc->layers[0].offset[1];
   if (!fstat(fd,st) && st->st_size == desc->objects[0].size &&
       desc->num_objects == 1 && desc->num_layers == 1 && desc->layers[0].num_planes == 2 &&
       desc->objects[0].drm_format_modifier == I915_FORMAT_MOD_4_TILED &&
       !desc->layers[0].offset[0] && pitch == desc->layers[0].pitch[1] &&
       (desc->fourcc == VA_FOURCC_NV12 || desc->fourcc == VA_FOURCC_P010) &&
       gpup_tile4_layout(desc->width,desc->height,desc->fourcc == VA_FOURCC_P010,pitch,uv,st->st_size))
      return true;
   close(fd);
   return false;
}

static cl_mem media_create(cl_context ctx, cl_mem_flags flags, VASurfaceID *id, cl_uint plane, cl_int *err) {
   if (!ctx) return result(NULL,err,CL_INVALID_CONTEXT);
   if (flags!=CL_MEM_READ_ONLY && !media_enabled()) return result(NULL,err,CL_INVALID_VALUE);
   if (!flags) flags=CL_MEM_READ_WRITE;
   if (plane > 1 || (flags!=CL_MEM_READ_ONLY && flags!=CL_MEM_WRITE_ONLY && flags!=CL_MEM_READ_WRITE)) return result(NULL,err,CL_INVALID_VALUE);
   VADRMPRIMESurfaceDescriptor d;
   struct stat st;
   if (!id || !media_export(ctx,*id,&d,&st))
      return result(NULL,err,CL_INVALID_VA_API_MEDIA_SURFACE_INTEL);
   int fd=d.objects[0].fd;
   cl_mem m=calloc(1,sizeof *m);
   if (!m) { close(fd); return result(NULL,err,CL_OUT_OF_HOST_MEMORY); }
   pthread_mutex_lock(&ctx->lock);
   struct media_allocation *a=NULL;
   cl_int rc=CL_SUCCESS;
   for (cl_mem it=ctx->buffers; it; it=it->next) {
      if (it->dev != st.st_dev || it->ino != st.st_ino) continue;
      if (!it->image.allocation || it->image.id != *id || it->image.plane == plane) {
         rc=CL_INVALID_VA_API_MEDIA_SURFACE_INTEL;
         goto done;
      }
      a=it->image.allocation;
   }
   if (!a) {
      a=calloc(1,sizeof *a);
      if (!a || acquire_frame(&ctx->gpu,&a->frame,st.st_size,fd)) {
         free(a);
         rc=CL_MEM_OBJECT_ALLOCATION_FAILURE;
         goto done;
      }
   }
   a->views++;
   m->image=(struct media_image){.origin=id,.id=*id,.allocation=a,.plane=plane,
        .width=d.width>>plane,.height=d.height>>plane,.pitch=d.layers[0].pitch[plane],
        .start=d.layers[0].offset[plane],.pixel=(1u+(d.fourcc==VA_FOURCC_P010))<<plane};
   m->bytes=(size_t)m->image.pitch*m->image.height;
   m->ino=st.st_ino;
   m->dev=st.st_dev;
   m->flags=flags;
   m->external=true;
   m->table=&dispatch;
   atomic_init(&m->refs,1);
   retain_context(ctx);
   m->ctx=ctx;
   m->next=ctx->buffers;
   ctx->buffers=m;
done:
   pthread_mutex_unlock(&ctx->lock);
   close(fd);
   if (rc) { free(m); m=NULL; }
   return result(m,err,rc);
}

static cl_int media_info(cl_mem m, cl_image_info id, size_t cap, void *out, size_t *len) {
   if (!m) return CL_INVALID_MEM_OBJECT;
   const struct media_image *im=&m->image;
   if (!im->allocation)
      return id==CL_IMAGE_VA_API_PLANE_INTEL ? CL_INVALID_VA_API_MEDIA_SURFACE_INTEL : CL_INVALID_MEM_OBJECT;
   cl_image_format f={im->plane ? CL_RG : CL_R, (im->pixel>>im->plane)==2 ? CL_UNORM_INT16 : CL_UNORM_INT8};
   switch (id) {
   case CL_IMAGE_VA_API_PLANE_INTEL: VALUE(cl_uint,im->plane);
   case CL_IMAGE_WIDTH: VALUE(size_t,im->width);
   case CL_IMAGE_HEIGHT: VALUE(size_t,im->height);
   case CL_IMAGE_ROW_PITCH: VALUE(size_t,im->pitch);
   case CL_IMAGE_ELEMENT_SIZE: VALUE(size_t,im->pixel);
   case CL_IMAGE_SLICE_PITCH: case CL_IMAGE_DEPTH: case CL_IMAGE_ARRAY_SIZE: VALUE(size_t,0);
   case CL_IMAGE_NUM_MIP_LEVELS: case CL_IMAGE_NUM_SAMPLES: VALUE(cl_uint,0);
   case CL_IMAGE_BUFFER: VALUE(cl_mem,NULL);
   case CL_IMAGE_FORMAT: return info(cap,out,len,&f,sizeof f);
   default: return CL_INVALID_VALUE;
   }
}

static cl_int media_access(cl_command_queue q, cl_uint n, const cl_mem *list, bool take) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!n || !list) return CL_INVALID_VALUE;
   cl_context ctx=q->ctx;
   cl_int rc=CL_SUCCESS;
   pthread_mutex_lock(&ctx->lock);
   for (cl_uint i=0;i<n && !rc;i++) {
      cl_mem m=list[i];
      if (!member(ctx,m) || !m->image.allocation) rc=CL_INVALID_MEM_OBJECT;
      else if (m->acquired==take) rc=take ? CL_VA_API_MEDIA_SURFACE_ALREADY_ACQUIRED_INTEL :
                                            CL_VA_API_MEDIA_SURFACE_NOT_ACQUIRED_INTEL;
      else if (take) {
         // Sync the VA producer and reject stale IDs after a pool change.
         VADRMPRIMESurfaceDescriptor d;
         struct stat st;
         if (!media_export(ctx,m->image.id,&d,&st)) rc=CL_INVALID_VA_API_MEDIA_SURFACE_INTEL;
         else {
            close(d.objects[0].fd);
            if (m->dev!=st.st_dev || m->ino!=st.st_ino || m->image.pitch!=d.layers[0].pitch[0] ||
                m->image.start!=d.layers[0].offset[m->image.plane]) rc=CL_INVALID_VA_API_MEDIA_SURFACE_INTEL;
         }
      }
      for (cl_uint j=0;j<i;j++) if (m==list[j]) rc=CL_INVALID_VALUE;
   }
   if (!rc) for (cl_uint i=0;i<n;i++) list[i]->acquired=take;
   pthread_mutex_unlock(&ctx->lock);
   return rc;
}
static cl_int media_acquire(cl_command_queue q, cl_uint n, const cl_mem *m, cl_uint nw,
                            const cl_event *wait, cl_event *e) {
   if ((nw || wait) && event_wait(nw,wait)) return CL_INVALID_EVENT_WAIT_LIST;
   cl_int rc=media_access(q,n,m,true);
   return rc ? rc : event_complete(q,CL_COMMAND_ACQUIRE_VA_API_MEDIA_SURFACES_INTEL,e);
}
static cl_int media_release(cl_command_queue q, cl_uint n, const cl_mem *m, cl_uint nw,
                            const cl_event *wait, cl_event *e) {
   if ((nw || wait) && event_wait(nw,wait)) return CL_INVALID_EVENT_WAIT_LIST;
   cl_int rc=media_access(q,n,m,false);
   return rc ? rc : event_complete(q,CL_COMMAND_RELEASE_VA_API_MEDIA_SURFACES_INTEL,e);
}

static cl_int media_copy(cl_command_queue q, cl_mem src, cl_mem dst, const size_t *origin,
                         const size_t *region, size_t offset, cl_uint nw, const cl_event *wait, cl_event *event) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (nw || wait || event) return CL_INVALID_OPERATION;
   cl_context ctx=q->ctx;
   pthread_mutex_lock(&ctx->lock);
   cl_int rc=CL_INVALID_MEM_OBJECT;
   if (!member(ctx,src) || !member(ctx,dst) || !src->image.allocation || dst->external ||
       (src->flags & CL_MEM_WRITE_ONLY) || (dst->flags & CL_MEM_READ_ONLY)) goto end;
   if (!src->acquired) { rc=CL_VA_API_MEDIA_SURFACE_NOT_ACQUIRED_INTEL; goto end; }
   const struct media_image *im=&src->image;
   rc=CL_INVALID_VALUE;
   if (!origin || !region || origin[2] || region[2]!=1 || !region[0] || !region[1] ||
       origin[0]>=im->width || region[0]>im->width-origin[0] ||
       origin[1]>=im->height || region[1]>im->height-origin[1] ||
       offset>dst->bytes || region[0]*region[1]*im->pixel>dst->bytes-offset ||
       ((origin[0]*im->pixel | region[0]*im->pixel | offset)&3)) goto end;
   static const uint8_t isa[]={
#include "tile.inc"
   };
   uintptr_t from=im->allocation->frame.addr+im->start, to=dst->frame.addr+offset;
   const uint32_t direct[8]={0,0,0,0,from,from>>32,to,to>>32};
   const uint32_t args[16]={region[0]*im->pixel/4,im->pitch,origin[0]*im->pixel/4,origin[1]};
   rc=compute_dispatch(&ctx->gpu,isa,sizeof isa,direct,args,2*region[1],from,to) ?
      CL_OUT_OF_RESOURCES : CL_SUCCESS;
end:
   pthread_mutex_unlock(&ctx->lock);
   return rc;
}
