// SPDX-License-Identifier: MIT
// Test-only application using an FFmpeg pool of GBM-allocated targets.
// The client owns the original GBM buffers. No driver-private allocator.
#include "decode.c"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <gbm/main/gbm.h>
#include <va/va_drmcommon.h>
#include <drm_fourcc.h>

static struct gbm_device *g;
static VADisplay display;
static struct gbm_bo *slots[256];
static int linear;
static unsigned imported;

static void retire(void *opaque,uint8_t *data) {
   VASurfaceID id=(uintptr_t)data;
   vaDestroySurfaces(display,&id,1);
   gbm_bo_destroy(slots[id]);
   slots[id]=NULL;
}
// A client can retain the DMA-BUF before the first picture is decoded.
static AVBufferRef *preexport(AVHWFramesContext *f,size_t size) {
   int ten=f->sw_format==AV_PIX_FMT_P010;
   unsigned rt=ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420;
   uint64_t mod=DRM_FORMAT_MOD_LINEAR;
   VADRMFormatModifierList list={.num_modifiers=1,.modifiers=&mod};
   VASurfaceAttrib attr={.type=VASurfaceAttribDRMFormatModifiers,.flags=VA_SURFACE_ATTRIB_SETTABLE,
                          .value={.type=VAGenericValueTypePointer,.value.p=&list}};
   VASurfaceID id;
   if (vaCreateSurfaces(display,rt,f->width,f->height,&id,1,&attr,linear==3)) return NULL;
   VADRMPRIMESurfaceDescriptor d;
   if (!id || id>=256 || slots[id] ||
       vaExportSurfaceHandle(display,id,VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                             VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,&d))
      goto fail;
   if (d.num_objects!=1 || d.objects[0].drm_format_modifier!=mod || d.num_layers!=2 ||
       d.layers[0].drm_format!=(ten ? DRM_FORMAT_R16 : DRM_FORMAT_R8) ||
       d.layers[1].drm_format!=(ten ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88)) {
      for (unsigned i=0;i<d.num_objects;i++) close(d.objects[i].fd);
      goto fail;
   }
   struct gbm_import_fd_modifier_data input={
      .width=d.width,.height=d.height,.format=ten?DRM_FORMAT_P010:DRM_FORMAT_NV12,.num_fds=1,
      .fds={d.objects[0].fd},.strides={d.layers[0].pitch[0],d.layers[1].pitch[0]},
      .offsets={0,d.layers[1].offset[0]},.modifier=mod};
   slots[id]=gbm_bo_import(g,GBM_BO_IMPORT_FD_MODIFIER,&input,GBM_BO_USE_LINEAR);
   close(d.objects[0].fd);
   if (!slots[id]) goto fail;
   imported++;
   AVBufferRef *ref=av_buffer_create((uint8_t *)(uintptr_t)id,size,retire,NULL,0);
   if (!ref) retire(NULL,(uint8_t *)(uintptr_t)id);
   return ref;
fail:
   vaDestroySurfaces(display,&id,1);
   return NULL;
}
static AVBufferRef *take(void *opaque,size_t size) {
   if (linear>=2) return preexport(opaque,size);
   AVHWFramesContext *f=opaque;
   int ten=f->sw_format==AV_PIX_FMT_P010;
   unsigned w=f->width,h=f->height;
   uint32_t fmt=ten?DRM_FORMAT_P010:DRM_FORMAT_NV12;
   uint32_t fourcc=ten?VA_FOURCC_P010:VA_FOURCC_NV12;
   uint64_t mod=linear ? DRM_FORMAT_MOD_LINEAR :
      gbm_device_get_format_modifier_plane_count(g,fmt,I915_FORMAT_MOD_Y_TILED)==2 ?
      I915_FORMAT_MOD_Y_TILED : I915_FORMAT_MOD_4_TILED;
   struct gbm_bo *bo=gbm_bo_create_with_modifiers2(g,w,h,fmt,&mod,1,0);
   if (!bo) { fprintf(stderr,"GBM create failed\n"); return NULL; }
   int fd=gbm_bo_get_fd(bo),second=gbm_bo_get_fd_for_plane(bo,1);
   unsigned pitch=gbm_bo_get_stride(bo),uv=gbm_bo_get_offset(bo,1);
   VASurfaceID id=VA_INVALID_ID;
   struct stat st;
   if (fd<0 || second<0 || fstat(fd,&st)) goto fail;
   VADRMPRIMESurfaceDescriptor d={
      .fourcc=fourcc,.width=w,.height=h,.num_objects=2,
      .objects={{fd,st.st_size,mod},{second,st.st_size,mod}},.num_layers=1,
      .layers={{.drm_format=fmt,.num_planes=2,.object_index={0,1},.offset={0,uv},.pitch={pitch,pitch}}}};
   uintptr_t handle=fd;
   VASurfaceAttribExternalBuffers ext={.pixel_format=fourcc,.width=w,.height=h,
      .data_size=st.st_size,.num_planes=2,.pitches={pitch,pitch},.offsets={0,uv},
      .buffers=&handle,.num_buffers=1};
   VASurfaceAttrib attrs[]={
      {.type=VASurfaceAttribMemoryType,.flags=VA_SURFACE_ATTRIB_SETTABLE,
       .value={.type=VAGenericValueTypeInteger,.value.i=linear?VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME:
                                                                VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2}},
      {.type=VASurfaceAttribExternalBufferDescriptor,.flags=VA_SURFACE_ATTRIB_SETTABLE,
       .value={.type=VAGenericValueTypePointer,.value.p=linear?(void *)&ext:(void *)&d}}};
   unsigned rt=ten?VA_RT_FORMAT_YUV420_10:VA_RT_FORMAT_YUV420;
   // An undersized UV offset has to be rejected without consuming the slot.
   ext.offsets[1]--;
   d.layers[0].offset[1]--;
   if (vaCreateSurfaces(display,rt,w,h,&id,1,attrs,2)==VA_STATUS_SUCCESS) goto fail;
   ext.offsets[1]++;
   d.layers[0].offset[1]++;
   if (vaCreateSurfaces(display,rt,w,h,&id,1,attrs,2) || !id || id>=256 || slots[id]) goto fail;
   close(fd);
   close(second);
   slots[id]=bo;
   imported++;
   AVBufferRef *ref=av_buffer_create((uint8_t *)(uintptr_t)id,size,retire,NULL,0);
   if (!ref) retire(NULL,(uint8_t *)(uintptr_t)id);
   return ref;
fail:
   if (fd>=0) close(fd);
   if (second>=0) close(second);
   gbm_bo_destroy(bo);
   return NULL;
}
static void free_pool(AVHWFramesContext *hw) { av_buffer_pool_uninit(&hw->pool); }
static enum AVPixelFormat select_pool(AVCodecContext *ctx,const enum AVPixelFormat *fmts) {
   if (select_va(ctx,fmts)!=AV_PIX_FMT_VAAPI ||
       avcodec_get_hw_frames_parameters(ctx,dev,AV_PIX_FMT_VAAPI,&ctx->hw_frames_ctx)<0)
      return AV_PIX_FMT_NONE;
   AVHWFramesContext *hw=(void *)ctx->hw_frames_ctx->data;
   // Dynamic pool. FFmpeg may probe one surface before creating the context.
   hw->initial_pool_size=0;
   hw->pool=av_buffer_pool_init2(sizeof(VASurfaceID),hw,take,NULL);
   hw->free=free_pool;
   if (!hw->pool || av_hwframe_ctx_init(ctx->hw_frames_ctx)<0) return AV_PIX_FMT_NONE;
   return AV_PIX_FMT_VAAPI;
}
static int test_caps(void) {
   VAProfile profiles[32];
   int n=0;
   if (vaMaxNumProfiles(display)>32 || vaMaxNumEntrypoints(display)>8 ||
       vaMaxNumConfigAttributes(display)>24 || vaQueryConfigProfiles(display,profiles,&n)) return -1;
   int total=0;
   for (int i=0;i<n;i++) {
      VAEntrypoint e[8];
      int m=0;
      if (vaQueryConfigEntrypoints(display,profiles[i],e,&m)) return -1;
      for (int j=0;j<m;j++) {
         VAConfigID a,b;
         if (vaCreateConfig(display,profiles[i],e[j],NULL,0,&a) ||
             vaCreateConfig(display,profiles[i],e[j],NULL,0,&b) || a==b) return -1;
         unsigned count=0;
         VASurfaceAttrib attrs[16];
         if (vaQuerySurfaceAttributes(display,a,NULL,&count) || count<5 || count>16) return -1;
         unsigned short_count=count-1;
         if (vaQuerySurfaceAttributes(display,a,attrs,&short_count)!=VA_STATUS_ERROR_MAX_NUM_EXCEEDED ||
             short_count!=count || vaQuerySurfaceAttributes(display,a,attrs,&count)) return -1;
         int limits=0;
         for (unsigned k=0;k<count;k++) {
            if (attrs[k].type==VASurfaceAttribMaxWidth && attrs[k].value.value.i>=3840) limits|=1;
            int max_h=profiles[i]==VAProfileAV1Profile0 && e[j]==VAEntrypointEncSliceLP ? 2176 : 2160;
            if (attrs[k].type==VASurfaceAttribMaxHeight && attrs[k].value.value.i==max_h) limits|=2;
         }
         VAConfigAttrib q[24];
         VAProfile p;
         VAEntrypoint entry;
         int size;
         if (limits!=3 || vaDestroyConfig(display,a) ||
             vaQueryConfigAttributes(display,a,&p,&entry,q,&size)!=VA_STATUS_ERROR_INVALID_CONFIG ||
             vaQueryConfigAttributes(display,b,&p,&entry,q,&size) || p!=profiles[i] || entry!=e[j] ||
             size<1 || q[0].type!=VAConfigAttribRTFormat || !q[0].value || vaDestroyConfig(display,b)) return -1;
         total++;
      }
   }
   return total;
}
int start_pool(const char *path,int use_linear) {
   CHECK(start(path,&display));
   int fd=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
   if (fd<0 || !(g=gbm_create_device(fd)) || strcmp(gbm_device_get_backend_name(g),"accelp")) return -1;
   // Also exercise a truly empty render-target list before any surface exists.
   VAConfigID config;
   VAContextID context;
   if (vaCreateConfig(display,VAProfileH264High,VAEntrypointVLD,NULL,0,&config) ||
       vaCreateContext(display,config,320,192,VA_PROGRESSIVE,NULL,0,&context) ||
       vaDestroyContext(display,context) || vaDestroyConfig(display,config)) return -1;
   codec->get_format=select_pool;
   linear=use_linear;
   return test_caps();
}
int original(unsigned id,unsigned *pitch,unsigned *uv,unsigned *size) {
   if (id>=256 || !slots[id] || vaSyncSurface(display,id)) return -1;
   struct gbm_bo *bo=slots[id];
   int fd=gbm_bo_get_fd(bo);
   struct stat st;
   if (fd<0 || fstat(fd,&st)) return -1;
   *pitch=gbm_bo_get_stride(bo);
   *uv=gbm_bo_get_offset(bo,1);
   *size=st.st_size;
   if (linear!=1) {
      VADRMPRIMESurfaceDescriptor d;
      if (vaExportSurfaceHandle(display,id,VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                VA_EXPORT_SURFACE_READ_ONLY|VA_EXPORT_SURFACE_COMPOSED_LAYERS,&d)) return -1;
      struct stat other;
      int same=!fstat(d.objects[0].fd,&other) && other.st_ino==st.st_ino && other.st_dev==st.st_dev;
      close(d.objects[0].fd);
      if (!same) return -1;
   }
   return fd;
}
int end_pool(void) {
   end_decode();
   int fd=gbm_device_get_fd(g);
   gbm_device_destroy(g);
   close(fd);
   for (unsigned i=0;i<256;i++) if (slots[i]) return -1;
   return imported;
}
