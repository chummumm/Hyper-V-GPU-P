// SPDX-License-Identifier: MIT
// In-order queues, synchronous execution, media sharing and optional Intel OpenCL C compilation.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../../mesa/iris/c23.h"
#define CL_TARGET_OPENCL_VERSION 300
#include <CL/cl_icd.h>
#include <CL/cl_va_api_media_sharing_intel.h>
#include <va/va_backend.h>
#include <va/va_drmcommon.h>
#include <drm_fourcc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <limits.h>
#include "device.h"
#include "shared.h"
#include "compute.h"
#include "cl_compiler.h"
#include "media_layout.h"

extern VADriverContextP gpup_va_context(VADisplay display);
struct media_image {
   VASurfaceID *origin;
   VASurfaceID id;
   unsigned plane, width, height, pitch, start, pixel;
   struct media_allocation {
      struct gpup_frame frame;
      unsigned views;
   } *allocation;
};

#define BUILTIN "gpup_plane_xor"
static bool media_enabled(void) {
   const char *v=secure_getenv("GPUP_MEDIA_ICD");
   return v && !strcmp(v,"1");
}
#define SHARING "cl_intel_va_api_media_sharing "
#define EXTERNAL "cl_khr_external_memory cl_khr_external_memory_dma_buf"
static const cl_icd_dispatch dispatch;
struct _cl_platform_id { const cl_icd_dispatch *table; };
struct _cl_device_id { const cl_icd_dispatch *table; };
static struct _cl_platform_id platform = {&dispatch};
static struct _cl_device_id device = {&dispatch};
static _Atomic(const struct gpup_backend *) compute_hw;

#define OBJECT const cl_icd_dispatch *table; atomic_uint refs
struct _cl_context {
   OBJECT;
   pthread_mutex_t lock;
   struct gpu gpu;
   cl_mem buffers;
   VADisplay display;
   cl_context_properties props[7];
   unsigned nprops;
};
struct _cl_command_queue { OBJECT; cl_context ctx; };
struct _cl_mem {
   OBJECT;
   cl_context ctx;
   cl_mem next;
   struct gpup_frame frame;
   dev_t dev;
   ino_t ino;
   cl_mem_flags flags;
   size_t bytes;
   void *mapped;
   bool external, acquired;
   struct media_image image;
};
struct _cl_program {
   OBJECT;
   cl_context ctx;
   cl_build_status status;
   char *source;
   size_t bytes;
   struct jit_module *module;
   atomic_uint attached;
   char log[JIT_LOG], options[1025];
};
struct _cl_event { OBJECT; cl_command_queue queue; cl_command_type type; };
struct _cl_kernel {
   OBJECT;
   cl_program program;
   const struct jit_kernel *jit;
   uint8_t payload[JIT_PAYLOAD+8*JIT_ARGS];
   cl_mem buffers[2];
   unsigned calls;
   uint32_t args[4];
   unsigned set;
};
#undef OBJECT

static cl_int info(size_t cap, void *out, size_t *len, const void *value, size_t n) {
   if (out && cap < n) return CL_INVALID_VALUE;
   if (out) memcpy(out, value, n);
   if (len) *len = n;
   return CL_SUCCESS;
}
#define STRING(s) return info(cap, out, len, s, strlen(s) + 1)
#define VALUE(t,x) return info(cap, out, len, &(t){x}, sizeof(t))

static cl_int platforms(cl_uint n, cl_platform_id *p, cl_uint *count) {
   if ((!p && !count) || (p && !n)) return CL_INVALID_VALUE;
   if (p) *p = &platform;
   if (count) *count = 1;
   return CL_SUCCESS;
}
static cl_int platform_info(cl_platform_id p, cl_platform_info id, size_t cap, void *out, size_t *len) {
   if (p != &platform) return CL_INVALID_PLATFORM;
   switch (id) {
   case CL_PLATFORM_NAME: STRING("GPU-P interop prototype");
   case CL_PLATFORM_VENDOR: STRING("accelp");
   case CL_PLATFORM_PROFILE: STRING("EMBEDDED_PROFILE");
   case CL_PLATFORM_VERSION: STRING("OpenCL 3.0 GPU-P experimental subset");
   case CL_PLATFORM_EXTENSIONS:
      if (media_enabled()) STRING("cl_khr_icd " SHARING EXTERNAL);
      STRING("cl_khr_icd " EXTERNAL);
   case CL_PLATFORM_ICD_SUFFIX_KHR: STRING("GPUP");
   case CL_PLATFORM_EXTERNAL_MEMORY_IMPORT_HANDLE_TYPES_KHR:
      VALUE(cl_external_memory_handle_type_khr, CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR);
   default: return CL_INVALID_VALUE;
   }
}
static cl_int devices(cl_platform_id p, cl_device_type type, cl_uint n, cl_device_id *d,
                      cl_uint *count) {
   if (p != &platform) return CL_INVALID_PLATFORM;
   if ((!d && !count) || (d && !n)) return CL_INVALID_VALUE;
   if (count) *count = 0;
   if (!(type & (CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_DEFAULT))) return CL_DEVICE_NOT_FOUND;
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   struct gpu probe = {.fd = -1};
   if (fd < 0) return CL_DEVICE_NOT_FOUND;
   int rc = init_hw(&probe, fd, UNIT, GPUP_COMPUTE);
   close(fd);
   const struct gpup_backend *hw = probe.hw;
   if (rc || shutdown_hw(&probe) || !hw->compiler_device) return CL_DEVICE_NOT_FOUND;
   const struct gpup_backend *expected = NULL;
   if (!atomic_compare_exchange_strong(&compute_hw, &expected, hw) && expected != hw)
      return CL_DEVICE_NOT_FOUND;
   if (d) *d = &device;
   if (count) *count = 1;
   return CL_SUCCESS;
}
static cl_int device_info(cl_device_id d, cl_device_info id, size_t cap, void *out, size_t *len) {
   const struct gpup_backend *hw = atomic_load(&compute_hw);
   if (d != &device || !hw) return CL_INVALID_DEVICE;
   switch (id) {
   case CL_DEVICE_NAME: STRING(hw->compute_name);
   case CL_DEVICE_VENDOR: STRING(hw->vendor_name);
   case CL_DEVICE_VENDOR_ID: VALUE(cl_uint, hw->vendor);
   case CL_DEVICE_PLATFORM: VALUE(cl_platform_id, &platform);
   case CL_DEVICE_TYPE: VALUE(cl_device_type, CL_DEVICE_TYPE_GPU);
   case CL_DEVICE_VERSION: STRING("OpenCL 3.0 GPU-P experimental subset");
   case CL_DRIVER_VERSION: STRING("gpup prototype");
   case CL_DEVICE_BUILT_IN_KERNELS: STRING(BUILTIN);
   case CL_DEVICE_EXTENSIONS:
      if (media_enabled()) STRING(SHARING EXTERNAL);
      STRING(EXTERNAL);
   case CL_DEVICE_MAX_WORK_GROUP_SIZE: VALUE(size_t, 1024);
   case CL_DEVICE_MAX_MEM_ALLOC_SIZE: VALUE(cl_ulong, DXGDRM_MAX_SIZE);
   case CL_DEVICE_ADDRESS_BITS: VALUE(cl_uint, 64);
   case CL_DEVICE_AVAILABLE: VALUE(cl_bool, CL_TRUE);
   case CL_DEVICE_IMAGE_SUPPORT: VALUE(cl_bool,media_enabled() ? CL_TRUE : CL_FALSE);
   case CL_DEVICE_IMAGE2D_MAX_WIDTH: VALUE(size_t,3840);
   case CL_DEVICE_IMAGE2D_MAX_HEIGHT: VALUE(size_t,2176);
   case CL_DEVICE_PROFILE: STRING("EMBEDDED_PROFILE");
   case CL_DEVICE_REFERENCE_COUNT: VALUE(cl_uint,1);
   case CL_DEVICE_LINKER_AVAILABLE: VALUE(cl_bool, CL_FALSE);
   case CL_DEVICE_COMPILER_AVAILABLE: VALUE(cl_bool, jit_compiler()!=NULL);
   case CL_DEVICE_OPENCL_C_VERSION: STRING("OpenCL C 1.2");
   case CL_DEVICE_MAX_WORK_ITEM_DIMENSIONS: VALUE(cl_uint,3);
   case CL_DEVICE_MAX_WORK_ITEM_SIZES: {
      const size_t sizes[]={1024,1024,1024};
      return info(cap,out,len,sizes,sizeof sizes);
   }
   case CL_DEVICE_EXTERNAL_MEMORY_IMPORT_HANDLE_TYPES_KHR:
      VALUE(cl_external_memory_handle_type_khr, CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR);
   default: return CL_INVALID_VALUE;
   }
}

static void *result(void *obj, cl_int *err, cl_int code) {
   if (err) *err = code;
   return obj;
}
#define RETAIN(type, name, error) \
   static cl_int retain_##name(type obj) { \
      if (!obj) return error; \
      atomic_fetch_add(&obj->refs, 1); \
      return CL_SUCCESS; \
   }
RETAIN(cl_context, context, CL_INVALID_CONTEXT)
RETAIN(cl_command_queue, queue, CL_INVALID_COMMAND_QUEUE)
RETAIN(cl_mem, memory, CL_INVALID_MEM_OBJECT)
RETAIN(cl_program, program, CL_INVALID_PROGRAM)
RETAIN(cl_kernel, kernel, CL_INVALID_KERNEL)
RETAIN(cl_event,event,CL_INVALID_EVENT)

static cl_context new_context(const cl_context_properties *props, cl_uint n, const cl_device_id *d,
                              void (*notify)(const char *, const void *, size_t, void *),
                              void *data, cl_int *err) {
   const cl_context_properties *start=props;
   VADisplay display = NULL;
   bool platform_seen = false, sync_seen = false;
   for (; props && *props; props += 2) {
      if (*props == CL_CONTEXT_PLATFORM && !platform_seen) {
         if (props[1] != (intptr_t)&platform) return result(NULL, err, CL_INVALID_PLATFORM);
         platform_seen = true;
      } else if (*props == CL_CONTEXT_VA_API_DISPLAY_INTEL && !display) {
         display = (VADisplay)props[1];
         if (!gpup_va_context(display)) return result(NULL, err, CL_INVALID_VA_API_MEDIA_ADAPTER_INTEL);
      } else if (*props == CL_CONTEXT_INTEROP_USER_SYNC && !sync_seen &&
                 (props[1] == CL_TRUE || props[1] == CL_FALSE)) sync_seen = true;
      else return result(NULL, err, CL_INVALID_PROPERTY);
   }
   if (n != 1 || !d || *d != &device) return result(NULL, err, CL_INVALID_DEVICE);
   if (!notify && data) return result(NULL, err, CL_INVALID_VALUE);
   cl_context ctx = calloc(1, sizeof *ctx);
   if (!ctx) return result(NULL, err, CL_OUT_OF_HOST_MEMORY);
   if (start) {
      ctx->nprops=props-start+1;
      memcpy(ctx->props,start,ctx->nprops*sizeof(*start));
   }
   ctx->display = display;
   ctx->table = &dispatch;
   atomic_init(&ctx->refs, 1);
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   if (fd < 0 || init_hw(&ctx->gpu, fd, KERNEL+JIT_CODE+UNIT, GPUP_COMPUTE)) {
      if (fd >= 0) close(fd);
      free(ctx);
      return result(NULL, err, CL_DEVICE_NOT_AVAILABLE);
   }
   close(fd);
   if (ctx->gpu.hw != atomic_load(&compute_hw) || pthread_mutex_init(&ctx->lock, NULL)) {
      shutdown_hw(&ctx->gpu);
      free(ctx);
      return result(NULL, err, CL_OUT_OF_RESOURCES);
   }
   return result(ctx, err, CL_SUCCESS);
}
static cl_int release_context(cl_context ctx) {
   if (!ctx) return CL_INVALID_CONTEXT;
   if (atomic_fetch_sub(&ctx->refs, 1) != 1) return CL_SUCCESS;
   int rc = shutdown_hw(&ctx->gpu);
   pthread_mutex_destroy(&ctx->lock);
   free(ctx);
   return rc ? CL_OUT_OF_RESOURCES : CL_SUCCESS;
}
static cl_command_queue new_queue(cl_context ctx, cl_device_id d, cl_command_queue_properties flags,
                                  cl_int *err) {
   if (!ctx) return result(NULL, err, CL_INVALID_CONTEXT);
   if (d != &device) return result(NULL, err, CL_INVALID_DEVICE);
   if (flags) return result(NULL, err, CL_INVALID_QUEUE_PROPERTIES);
   cl_command_queue q = calloc(1, sizeof *q);
   if (!q) return result(NULL, err, CL_OUT_OF_HOST_MEMORY);
   q->table = &dispatch;
   atomic_init(&q->refs, 1);
   retain_context(ctx);
   q->ctx = ctx;
   return result(q, err, CL_SUCCESS);
}
static cl_command_queue queue_props(cl_context ctx, cl_device_id d,
                                    const cl_queue_properties *props, cl_int *err) {
   if (props && *props && (*props != CL_QUEUE_PROPERTIES || props[1] || props[2]))
      return result(NULL, err, CL_INVALID_QUEUE_PROPERTIES);
   return new_queue(ctx, d, 0, err);
}
static cl_int release_queue(cl_command_queue q) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (atomic_fetch_sub(&q->refs, 1) != 1) return CL_SUCCESS;
   cl_context ctx = q->ctx;
   free(q);
   return release_context(ctx);
}
static cl_int finish(cl_command_queue q) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   pthread_mutex_lock(&q->ctx->lock);
   bool failed = q->ctx->gpu.failed;
   pthread_mutex_unlock(&q->ctx->lock);
   return failed ? CL_OUT_OF_RESOURCES : CL_SUCCESS;
}

// The DRM allocation is rounded to UNIT. Access and kernel bounds use the
// logical size requested by the caller, including non-page-aligned buffers.
static int transfer_buffer(cl_mem m, size_t offset, size_t n, void *host, bool write) {
   struct dma_buf_sync sync={.flags=DMA_BUF_SYNC_START | (write?DMA_BUF_SYNC_WRITE:DMA_BUF_SYNC_READ)};
   void *base=mmap(NULL,m->frame.size,PROT_READ|(write?PROT_WRITE:0),MAP_SHARED,m->frame.prime,0);
   if (base==MAP_FAILED) return -1;
   int rc=ioctl(m->frame.prime,DMA_BUF_IOCTL_SYNC,&sync);
   if (!rc) {
      uint8_t *device=(uint8_t *)base+offset;
      if (write) memcpy(device,host,n);
      else memcpy(host,device,n);
      sync.flags|=DMA_BUF_SYNC_END;
      rc=ioctl(m->frame.prime,DMA_BUF_IOCTL_SYNC,&sync);
   }
   return munmap(base,m->frame.size) || rc;
}

static cl_mem new_buffer(cl_context ctx, cl_mem_flags flags, size_t bytes, void *host, cl_int *err) {
   if (!ctx) return result(NULL,err,CL_INVALID_CONTEXT);
   if (!bytes || bytes>DXGDRM_MAX_SIZE) return result(NULL,err,CL_INVALID_BUFFER_SIZE);
   if (!!host!=!!(flags & CL_MEM_COPY_HOST_PTR))
      return result(NULL,err,CL_INVALID_HOST_PTR);
   cl_mem_flags access=flags & ~CL_MEM_COPY_HOST_PTR;
   if (!access) flags|=CL_MEM_READ_WRITE;
   else if (access!=CL_MEM_READ_ONLY && access!=CL_MEM_WRITE_ONLY && access!=CL_MEM_READ_WRITE)
      return result(NULL,err,CL_INVALID_VALUE);
   cl_mem m=calloc(1,sizeof *m);
   if (!m) return result(NULL,err,CL_OUT_OF_HOST_MEMORY);
   pthread_mutex_lock(&ctx->lock);
   if (acquire_frame(&ctx->gpu,&m->frame,(bytes+UNIT-1)&~(size_t)(UNIT-1),-1) ||
       (host && transfer_buffer(m,0,bytes,host,true))) {
      release_frame(&ctx->gpu,&m->frame);
      pthread_mutex_unlock(&ctx->lock);
      free(m);
      return result(NULL,err,CL_MEM_OBJECT_ALLOCATION_FAILURE);
   }
   m->table=&dispatch;
   atomic_init(&m->refs,1);
   retain_context(ctx);
   m->ctx=ctx;
   m->flags=flags;
   m->bytes=bytes;
   m->acquired=true;
   m->next=ctx->buffers;
   ctx->buffers=m;
   pthread_mutex_unlock(&ctx->lock);
   return result(m,err,CL_SUCCESS);
}

static cl_int memory_info(cl_mem m, cl_mem_info id, size_t cap, void *out, size_t *len) {
   if (!m) return CL_INVALID_MEM_OBJECT;
   switch (id) {
   case CL_MEM_TYPE: VALUE(cl_mem_object_type,m->image.allocation ? CL_MEM_OBJECT_IMAGE2D : CL_MEM_OBJECT_BUFFER);
   case CL_MEM_VA_API_MEDIA_SURFACE_INTEL:
      if (!m->image.allocation) return CL_INVALID_VA_API_MEDIA_SURFACE_INTEL;
      VALUE(VASurfaceID *,m->image.origin);
   case CL_MEM_FLAGS: VALUE(cl_mem_flags,m->flags);
   case CL_MEM_SIZE: VALUE(size_t,m->bytes);
   case CL_MEM_CONTEXT: VALUE(cl_context,m->ctx);
   case CL_MEM_REFERENCE_COUNT: VALUE(cl_uint,atomic_load(&m->refs));
   case CL_MEM_HOST_PTR: VALUE(void *,NULL);
   case CL_MEM_ASSOCIATED_MEMOBJECT: VALUE(cl_mem,NULL);
   case CL_MEM_OFFSET: VALUE(size_t,0);
   case CL_MEM_MAP_COUNT: VALUE(cl_uint,m->mapped!=NULL);
   default: return CL_INVALID_VALUE;
   }
}

// One binding per live DMA-BUF. Refuse aliases so a second import cannot
// modify a decoder-owned reference or bypass external ownership tracking.
static cl_mem import_buffer(cl_context ctx, const cl_mem_properties *props, cl_mem_flags flags,
                            size_t bytes, void *host, cl_int *err) {
   if (!ctx) return result(NULL, err, CL_INVALID_CONTEXT);
   if (!props || !*props) return new_buffer(ctx,flags,bytes,host,err);
   if (*props != CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR ||
       props[1] > INT_MAX || props[2]) return result(NULL, err, CL_INVALID_PROPERTY);
   if (!bytes || bytes > DXGDRM_MAX_SIZE || bytes % UNIT)
      return result(NULL, err, CL_INVALID_BUFFER_SIZE);
   if (host) return result(NULL, err, CL_INVALID_HOST_PTR);
   if (!flags) flags = CL_MEM_READ_WRITE;
   if (flags != CL_MEM_READ_ONLY && flags != CL_MEM_WRITE_ONLY && flags != CL_MEM_READ_WRITE)
      return result(NULL, err, CL_INVALID_VALUE);
   int fd = (int)props[1];
   struct stat st;
   if (fstat(fd, &st) || (uint64_t)st.st_size != bytes ||
       (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDWR)
      return result(NULL, err, CL_INVALID_VALUE);
   cl_mem m = calloc(1, sizeof *m);
   if (!m) return result(NULL, err, CL_OUT_OF_HOST_MEMORY);
   pthread_mutex_lock(&ctx->lock);
   for (cl_mem it = ctx->buffers; it; it = it->next) {
      if (st.st_ino == it->ino && st.st_dev == it->dev) {
         pthread_mutex_unlock(&ctx->lock);
         free(m);
         return result(NULL, err, CL_INVALID_OPERATION);
      }
   }
   if (acquire_frame(&ctx->gpu, &m->frame, bytes, fd)) {
      pthread_mutex_unlock(&ctx->lock);
      free(m);
      return result(NULL, err, CL_MEM_OBJECT_ALLOCATION_FAILURE);
   }
   close(fd); // Successful import consumes the supplied fd. frame owns a dup.
   m->table = &dispatch;
   atomic_init(&m->refs, 1);
   retain_context(ctx);
   m->ctx = ctx;
   m->flags = flags;
   m->external = true;
   m->bytes = bytes;
   m->dev = st.st_dev;
   m->ino = st.st_ino;
   m->next = ctx->buffers;
   ctx->buffers = m;
   pthread_mutex_unlock(&ctx->lock);
   return result(m, err, CL_SUCCESS);
}
static cl_int release_memory(cl_mem m) {
   if (!m) return CL_INVALID_MEM_OBJECT;
   if (atomic_fetch_sub(&m->refs, 1) != 1) return CL_SUCCESS;
   cl_context ctx = m->ctx;
   pthread_mutex_lock(&ctx->lock);
   cl_mem *link = &ctx->buffers;
   while (*link != m) link = &(*link)->next;
   *link = m->next;
   int rc = 0;
   if (m->image.allocation) {
      if (!--m->image.allocation->views) {
         rc = release_frame(&ctx->gpu, &m->image.allocation->frame);
         free(m->image.allocation);
      }
   } else rc = release_frame(&ctx->gpu, &m->frame);
   pthread_mutex_unlock(&ctx->lock);
   free(m);
   return (release_context(ctx) || rc) ? CL_OUT_OF_RESOURCES : CL_SUCCESS;
}
static bool member(cl_context ctx, cl_mem m) {
   for (cl_mem it = ctx->buffers; it; it = it->next)
      if (it == m) return true;
   return false;
}
static cl_int host_io(cl_command_queue q, cl_mem m, size_t offset, size_t n, void *host,
                      cl_uint nw, const cl_event *wait, cl_event *event, bool write) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (nw || wait || event) return CL_INVALID_OPERATION;
   cl_context ctx=q->ctx;
   cl_int rc=CL_SUCCESS;
   pthread_mutex_lock(&ctx->lock);
   if (!member(ctx,m)) rc=CL_INVALID_MEM_OBJECT;
   // External frames use tiled video layouts and explicit ownership.
   if (!rc && m->external) rc=CL_INVALID_OPERATION;
   if (!rc && (!host || !n || offset>m->bytes || n>m->bytes-offset)) rc=CL_INVALID_VALUE;
   if (!rc && (ctx->gpu.failed || transfer_buffer(m,offset,n,host,write))) rc=CL_OUT_OF_RESOURCES;
   pthread_mutex_unlock(&ctx->lock);
   return rc;
}
static cl_int read_buffer(cl_command_queue q, cl_mem m, cl_bool blocking, size_t offset, size_t n,
                          void *dst, cl_uint nw, const cl_event *wait, cl_event *event) {
   return host_io(q,m,offset,n,dst,nw,wait,event,false);
}
static cl_int write_buffer(cl_command_queue q, cl_mem m, cl_bool blocking, size_t offset, size_t n,
                           const void *src, cl_uint nw, const cl_event *wait, cl_event *event) {
   return host_io(q,m,offset,n,(void *)src,nw,wait,event,true);
}
static cl_int ownership(cl_command_queue q, cl_uint n, const cl_mem *objects, bool acquire) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!n || !objects) return CL_INVALID_VALUE;
   cl_context ctx = q->ctx;
   cl_int rc = CL_SUCCESS;
   pthread_mutex_lock(&ctx->lock);
   for (cl_uint i = 0; i < n && !rc; i++) {
      if (!member(ctx, objects[i])) rc = CL_INVALID_MEM_OBJECT;
      else if (objects[i]->image.allocation || !objects[i]->external || objects[i]->acquired == acquire) rc = CL_INVALID_OPERATION;
      for (cl_uint j = 0; j < i; j++)
         if (objects[i] == objects[j]) rc = CL_INVALID_VALUE;
   }
   if (!rc)
      for (cl_uint i = 0; i < n; i++) objects[i]->acquired = acquire;
   pthread_mutex_unlock(&ctx->lock);
   return rc;
}
static cl_int acquire_external(cl_command_queue q, cl_uint n, const cl_mem *m, cl_uint nw,
                               const cl_event *wait, cl_event *event) {
   if (nw || wait || event) return CL_INVALID_OPERATION;
   return ownership(q, n, m, true);
}
static cl_int release_external(cl_command_queue q, cl_uint n, const cl_mem *m, cl_uint nw,
                               const cl_event *wait, cl_event *event) {
   if (nw || wait || event) return CL_INVALID_OPERATION;
   return ownership(q, n, m, false);
}

static cl_program builtin(cl_context ctx, cl_uint n, const cl_device_id *d, const char *names,
                          cl_int *err) {
   if (!ctx) return result(NULL, err, CL_INVALID_CONTEXT);
   if (n != 1 || !d || *d != &device) return result(NULL, err, CL_INVALID_DEVICE);
   if (!names || strcmp(names, BUILTIN)) return result(NULL, err, CL_INVALID_VALUE);
   cl_program p = calloc(1, sizeof *p);
   if (!p) return result(NULL, err, CL_OUT_OF_HOST_MEMORY);
   atomic_init(&p->attached,0);
   p->table = &dispatch;
   atomic_init(&p->refs, 1);
   retain_context(ctx);
   p->ctx = ctx;
   return result(p, err, CL_SUCCESS);
}
static cl_int release_program(cl_program p) {
   if (!p) return CL_INVALID_PROGRAM;
   if (atomic_fetch_sub(&p->refs, 1) != 1) return CL_SUCCESS;
   cl_context ctx = p->ctx;
   free_module(p->module);
   free(p->source);
   free(p);
   return release_context(ctx);
}
#include "cl_video.h"
#include "cl_dispatch.h"
static cl_kernel new_kernel_locked(cl_program p, const char *name, cl_int *err) {
   if (!p) return result(NULL, err, CL_INVALID_PROGRAM);
   if (p->source && p->status!=CL_BUILD_SUCCESS) return result(NULL,err,CL_INVALID_PROGRAM_EXECUTABLE);
   const struct jit_kernel *jit=NULL;
   if (!name) return result(NULL,err,CL_INVALID_KERNEL_NAME);
   if (p->module) {
      for (unsigned i=0;i<p->module->count;i++)
         if (!strcmp(name,p->module->kernels[i].name)) jit=&p->module->kernels[i];
      if (!jit) return result(NULL,err,CL_INVALID_KERNEL_NAME);
   } else if (strcmp(name,BUILTIN)) return result(NULL,err,CL_INVALID_KERNEL_NAME);
   cl_kernel k = calloc(1, sizeof *k);
   if (!k) return result(NULL, err, CL_OUT_OF_HOST_MEMORY);
   k->table = &dispatch;
   atomic_init(&k->refs, 1);
   retain_program(p);
   atomic_fetch_add(&p->attached,1);
   k->jit=jit;
   k->program = p;
   return result(k, err, CL_SUCCESS);
}
static cl_kernel new_kernel(cl_program p,const char *name,cl_int *err) {
   if (!p) return result(NULL,err,CL_INVALID_PROGRAM);
   pthread_mutex_lock(&p->ctx->lock);
   cl_kernel k=new_kernel_locked(p,name,err);
   pthread_mutex_unlock(&p->ctx->lock);
   return k;
}
static cl_int release_kernel(cl_kernel k) {
   if (!k) return CL_INVALID_KERNEL;
   if (atomic_fetch_sub(&k->refs, 1) != 1) return CL_SUCCESS;
   cl_program p = k->program;
   if (k->calls && getenv("GPUP_TRACE_CL"))
      fprintf(stderr,"gpup CL %s completed %u\n",k->jit?"compiled":"builtin",k->calls);
   atomic_fetch_sub(&p->attached,1);
   free(k);
   return release_program(p);
}
static cl_int set_arg(cl_kernel k, cl_uint i, size_t bytes, const void *arg) {
   if (!k) return CL_INVALID_KERNEL;
   if (k->jit) return jit_set(k,i,bytes,arg);
   if (i >= 6) return CL_INVALID_ARG_INDEX;
   if (!arg) return CL_INVALID_ARG_VALUE;
   if (bytes != (i < 2 ? sizeof(cl_mem) : sizeof(uint32_t))) return CL_INVALID_ARG_SIZE;
   if (i < 2) memcpy(&k->buffers[i], arg, bytes);
   else memcpy(&k->args[i-2], arg, bytes);
   k->set |= 1u << i;
   return CL_SUCCESS;
}
static cl_int enqueue(cl_command_queue q, cl_kernel k, cl_uint dims, const size_t *offset,
                      const size_t *global, const size_t *local, cl_uint nw,
                      const cl_event *wait, cl_event *event) {
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!k) return CL_INVALID_KERNEL;
   if (k->jit) return jit_enqueue(q,k,dims,offset,global,local,nw,wait,event);
   if (nw || wait || event) return CL_INVALID_OPERATION;
   if (dims != 1) return CL_INVALID_WORK_DIMENSION;
   if (offset && *offset) return CL_INVALID_GLOBAL_OFFSET;
   if (!global || !*global || *global > DXGDRM_MAX_SIZE / 4) return CL_INVALID_GLOBAL_WORK_SIZE;
   if (*global % 1024 || (local && *local != 1024)) return CL_INVALID_WORK_GROUP_SIZE;
   if (q->ctx != k->program->ctx) return CL_INVALID_CONTEXT;
   if (k->set != 63) return CL_INVALID_KERNEL_ARGS;
   cl_mem src = k->buffers[0], dst = k->buffers[1];
   cl_context ctx = q->ctx;
   pthread_mutex_lock(&ctx->lock);
   cl_int rc = CL_SUCCESS;
   if (!member(ctx, src) || !member(ctx, dst)) rc = CL_INVALID_MEM_OBJECT;
   else if (src->image.allocation || dst->image.allocation || src == dst || !src->acquired || !dst->acquired ||
            (src->flags & CL_MEM_WRITE_ONLY) || (dst->flags & CL_MEM_READ_ONLY))
      rc = CL_INVALID_OPERATION;
   else if (!k->args[0] || k->args[0] > src->bytes/4 ||
            k->args[0] > dst->bytes/4 || k->args[1] > k->args[0])
      rc = CL_INVALID_ARG_VALUE;
   else if (compute_plane(&ctx->gpu, src->frame.addr, dst->frame.addr, k->args, *global/1024))
      rc = CL_OUT_OF_RESOURCES;
   pthread_mutex_unlock(&ctx->lock);
   return rc;
}

#include "cl_media.h"
static void *lookup(const char *name) {
   if (!name) return NULL;
#define MEDIA_API(api,fn) if (!strcmp(name,#api)) { api##_fn typed = fn; return (void *)typed; }
   MEDIA_API(clGetDeviceIDsFromVA_APIMediaAdapterINTEL, media_devices)
   MEDIA_API(clCreateFromVA_APIMediaSurfaceINTEL, media_create)
   MEDIA_API(clEnqueueAcquireVA_APIMediaSurfacesINTEL, media_acquire)
   MEDIA_API(clEnqueueReleaseVA_APIMediaSurfacesINTEL, media_release)
#undef MEDIA_API
   if (!strcmp(name, "clIcdGetPlatformIDsKHR")) return platforms;
   if (!strcmp(name, "clEnqueueAcquireExternalMemObjectsKHR")) return acquire_external;
   if (!strcmp(name, "clEnqueueReleaseExternalMemObjectsKHR")) return release_external;
   return NULL;
}
static void *lookup_platform(cl_platform_id p, const char *name) {
   return p == &platform ? lookup(name) : NULL;
}
// Keep the dispatch table local to avoid interposition by libOpenCL.
void *clGetExtensionFunctionAddress(const char *name) { return lookup(name); }
cl_int clGetPlatformInfo(cl_platform_id p, cl_platform_info id, size_t cap, void *out, size_t *len) {
   return platform_info(p, id, cap, out, len);
}
cl_int clIcdGetPlatformIDsKHR(cl_uint n, cl_platform_id *p, cl_uint *count) {
   return platforms(n, p, count);
}
static const cl_icd_dispatch dispatch = {
   .clGetPlatformIDs = platforms, .clGetPlatformInfo = platform_info,
   .clGetDeviceIDs = devices, .clGetDeviceInfo = device_info,
   .clGetExtensionFunctionAddress = lookup, .clGetExtensionFunctionAddressForPlatform = lookup_platform,
   .clCreateContext = new_context, .clRetainContext = retain_context, .clReleaseContext = release_context,
   .clCreateCommandQueue = new_queue, .clCreateCommandQueueWithProperties = queue_props,
   .clRetainCommandQueue = retain_queue, .clReleaseCommandQueue = release_queue,
   .clGetContextInfo=ctx_info, .clGetSupportedImageFormats=image_formats, .clCreateImage=image_create,
   .clWaitForEvents=event_wait,.clRetainEvent=retain_event,.clReleaseEvent=event_drop,.clGetEventInfo=event_info,
   .clEnqueueMapBuffer=buffer_map,.clEnqueueUnmapMemObject=buffer_unmap,
   .clCreateProgramWithSource=source_program,.clBuildProgram=build_program,.clGetProgramBuildInfo=build_info,
   .clGetImageInfo = media_info, .clEnqueueCopyImageToBuffer = media_copy,
   .clCreateBuffer = new_buffer, .clGetMemObjectInfo = memory_info,
   .clEnqueueReadBuffer = read_buffer, .clEnqueueWriteBuffer = write_buffer,
   .clCreateBufferWithProperties = import_buffer, .clRetainMemObject = retain_memory,
   .clReleaseMemObject = release_memory, .clCreateProgramWithBuiltInKernels = builtin,
   .clRetainProgram = retain_program, .clReleaseProgram = release_program,
   .clGetProgramInfo=program_info,.clGetKernelInfo=kernel_info,.clGetKernelWorkGroupInfo=group_info,
   .clCreateKernel = new_kernel, .clRetainKernel = retain_kernel, .clReleaseKernel = release_kernel,
   .clSetKernelArg = set_arg, .clEnqueueNDRangeKernel = enqueue, .clFlush = finish, .clFinish = finish,
};
