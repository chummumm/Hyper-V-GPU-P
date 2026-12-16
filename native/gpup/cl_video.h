// SPDX-License-Identifier: MIT
// Only synchronous queues, completed events, and precompiled programs.
// No arbitrary OpenCL C compiler is exposed to applications.
#include "util/blake3/blake3.h"
#include <math.h>
extern int gpup_va_compute(VADisplay,VASurfaceID,int,VASurfaceID,int,bool);

static cl_int ctx_info(cl_context c,cl_context_info id,size_t cap,void *out,size_t *len) {
   if (!c) return CL_INVALID_CONTEXT;
   switch (id) {
   case CL_CONTEXT_NUM_DEVICES: VALUE(cl_uint,1);
   case CL_CONTEXT_DEVICES: VALUE(cl_device_id,&device);
   case CL_CONTEXT_REFERENCE_COUNT: VALUE(cl_uint,atomic_load(&c->refs));
   case CL_CONTEXT_PROPERTIES: return info(cap,out,len,c->props,c->nprops*sizeof(c->props[0]));
   default: return CL_INVALID_VALUE;
   }
}
static cl_int image_formats(cl_context ctx, cl_mem_flags f,cl_mem_object_type type,
                            cl_uint n,cl_image_format *out,cl_uint *count) {
   if (!ctx) return CL_INVALID_CONTEXT;
   if (out && !n) return CL_INVALID_VALUE;
   const cl_image_format formats[]={{CL_R,CL_UNORM_INT8},{CL_RG,CL_UNORM_INT8},
                                    {CL_R,CL_UNORM_INT16},{CL_RG,CL_UNORM_INT16}};
   unsigned num=type==CL_MEM_OBJECT_IMAGE2D ? 4 : 0;
   if (count) *count=num;
   if (out) memcpy(out,formats,(n<num?n:num)*sizeof(*out));
   return CL_SUCCESS;
}
static cl_mem image_create(cl_context c,cl_mem_flags f,const cl_image_format *fmt,
                           const cl_image_desc *desc,void *ptr,cl_int *err) {
   return result(NULL,err,CL_IMAGE_FORMAT_NOT_SUPPORTED);
}
static cl_int event_wait(cl_uint n,const cl_event *list) {
   if (!n || !list) return CL_INVALID_VALUE;
   for (unsigned i=0;i<n;i++)
      if (!list[i] || list[i]->table!=&dispatch) return CL_INVALID_EVENT;
   return CL_SUCCESS;
}
static cl_int event_complete(cl_command_queue q,cl_command_type type,cl_event *out) {
   if (!out) return CL_SUCCESS;
   cl_event e=calloc(1,sizeof *e);
   if (!e) return CL_OUT_OF_HOST_MEMORY;
   e->table=&dispatch;
   atomic_init(&e->refs,1);
   e->queue=q;
   e->type=type;
   retain_queue(q);
   *out=e;
   return 0;
}
static cl_int event_drop(cl_event e) {
   if (!e) return CL_INVALID_EVENT;
   if (atomic_fetch_sub(&e->refs,1)==1) {
      release_queue(e->queue);
      free(e);
   }
   return CL_SUCCESS;
}
static cl_int event_info(cl_event e,cl_event_info id,size_t cap,void *out,size_t *len) {
   if (!e) return CL_INVALID_EVENT;
   switch (id) {
   case CL_EVENT_COMMAND_QUEUE: VALUE(cl_command_queue,e->queue);
   case CL_EVENT_COMMAND_TYPE: VALUE(cl_command_type,e->type);
   case CL_EVENT_CONTEXT: VALUE(cl_context,e->queue->ctx);
   case CL_EVENT_COMMAND_EXECUTION_STATUS: VALUE(cl_int,CL_COMPLETE);
   case CL_EVENT_REFERENCE_COUNT: VALUE(cl_uint,atomic_load(&e->refs));
   default: return CL_INVALID_VALUE;
   }
}
// Map small ordinary buffers for diagnostics. Video planes are never mapped here.
static void *buffer_map(cl_command_queue q,cl_mem m,cl_bool block,cl_map_flags flags,
                         size_t off,size_t size,cl_uint n,const cl_event *wait,cl_event *evt,cl_int *err) {
   if (!q || !m || q->ctx!=m->ctx || !block || flags!=CL_MAP_READ || n || wait || evt ||
       m->external || !size || off>m->bytes || size>m->bytes-off)
      return result(NULL,err,CL_INVALID_VALUE);
   pthread_mutex_lock(&q->ctx->lock);
   void *copy=NULL;
   if (!m->mapped && (copy=malloc(size))) {
      if (transfer_buffer(m,off,size,copy,false)) { free(copy); copy=NULL; }
      if (copy) { m->mapped=copy; retain_memory(m); }
   }
   pthread_mutex_unlock(&q->ctx->lock);
   return result(copy,err,copy ? CL_SUCCESS : CL_MAP_FAILURE);
}
static cl_int buffer_unmap(cl_command_queue q,cl_mem m,void *ptr,cl_uint n,const cl_event *wait,cl_event *evt) {
   if (!q || !m || q->ctx!=m->ctx || !ptr || n || wait || evt) return CL_INVALID_VALUE;
   pthread_mutex_lock(&q->ctx->lock);
   bool match=m->mapped==ptr;
   if (match) { free(ptr); m->mapped=NULL; }
   pthread_mutex_unlock(&q->ctx->lock);
   return match ? release_memory(m) : CL_INVALID_VALUE;
}

static cl_program source_program(cl_context c,cl_uint n,const char **src,const size_t *sizes,cl_int *err) {
   if (!c || !src || !n || n>16) return result(NULL,err,CL_INVALID_VALUE);
   if (!media_enabled()) return result(NULL,err,CL_INVALID_OPERATION);
   blake3_hasher hash;
   blake3_hasher_init(&hash);
   size_t total=0;
   for (unsigned i=0;i<n;i++) {
      if (!src[i]) return result(NULL,err,CL_INVALID_VALUE);
      size_t bytes=sizes && sizes[i] ? sizes[i] : strlen(src[i]);
      if (bytes>1024*1024-total) return result(NULL,err,CL_INVALID_VALUE);
      total+=bytes;
      blake3_hasher_update(&hash,src[i],bytes);
   }
   uint8_t key[32]; char hex[65];
   blake3_hasher_finalize(&hash,key,sizeof key);
   for (unsigned i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",key[i]);
   cl_program p=calloc(1,sizeof *p);
   if (!p) return result(NULL,err,CL_OUT_OF_HOST_MEMORY);
   p->table=&dispatch; p->ctx=c; retain_context(c);
   atomic_init(&p->refs,1);
   p->source=true; p->status=CL_BUILD_NONE;
   // Exact FFmpeg Hable programs, BT.2020 PQ to BT.709. No dynamic code execution.
   if (!strcmp(hex,"02a15659351ded9cb648dd4d84033cc3f85977e92e76b63e1049ec1245b0b218")) p->chroma=1;
   if (!strcmp(hex,"bc30ee037e9200b474b7ef3aa623a97847d35fb8d8d6ab28cc688d9b9e6ceb93")) p->chroma=3;
   if (getenv("GPUP_TRACE_CL")) fprintf(stderr,"gpup CL source %zu %s variant %d\n",total,hex,p->chroma);
   return result(p,err,CL_SUCCESS);
}
static cl_int build_program(cl_program p,cl_uint n,const cl_device_id *list,const char *opts,
                            void (*cb)(cl_program,void*),void *data) {
   if (!p) return CL_INVALID_PROGRAM;
   if (n && (n!=1 || !list || *list!=&device)) return CL_INVALID_DEVICE;
   if (!p->source) return CL_INVALID_OPERATION;
   if (opts && *opts) return CL_INVALID_BUILD_OPTIONS;
   p->status=p->chroma ? CL_BUILD_SUCCESS : CL_BUILD_ERROR;
   int rc=p->chroma ? CL_SUCCESS : CL_BUILD_PROGRAM_FAILURE;
   if (cb) cb(p,data);
   return rc;
}
static cl_int build_info(cl_program p,cl_device_id d,cl_program_build_info id,
                         size_t cap,void *out,size_t *len) {
   if (!p) return CL_INVALID_PROGRAM;
   if (d!=&device) return CL_INVALID_DEVICE;
   switch (id) {
   case CL_PROGRAM_BUILD_STATUS: VALUE(cl_build_status,p->status);
   case CL_PROGRAM_BUILD_LOG:
      if (p->status==CL_BUILD_ERROR) STRING("No precompiled kernel for this source");
      STRING("");
   case CL_PROGRAM_BUILD_OPTIONS: STRING("");
   default: return CL_INVALID_VALUE;
   }
}
static cl_int tone_dispatch(cl_command_queue q, cl_kernel k, cl_uint dims, const size_t *offset,
                            const size_t *global,const size_t *local,cl_uint nw,
                            const cl_event *wait,cl_event *evt) {
   if (dims!=2 || !global || !local || local[0]!=16 || local[1]!=16 ||
       (offset && (offset[0] || offset[1]))) return CL_INVALID_WORK_GROUP_SIZE;
   if ((nw || wait) && event_wait(nw,wait)) return CL_INVALID_EVENT_WAIT_LIST;
   cl_context ctx=q->ctx;
   if (ctx!=k->program->ctx || !ctx->display) return CL_INVALID_CONTEXT;
   if (k->set!=63 || !isfinite(k->peak) || k->peak<=0 || k->peak>10000) return CL_INVALID_KERNEL_ARGS;
   cl_int rc=CL_INVALID_KERNEL_ARGS;
   pthread_mutex_lock(&ctx->lock);
   cl_mem *m=k->buffers;
   for (int i=0;i<5;i++) if (!member(ctx,m[i]) || !m[i]->acquired) goto end;
   if (m[4]->external || m[4]->bytes<532) goto end;
   for (int i=0;i<4;i++) {
      if (!m[i]->image.allocation || m[i]->image.plane!=(unsigned)i/2 ||
          m[i]->image.allocation!=m[i%2]->image.allocation ||
          m[i]->image.pixel!=(unsigned)(1+(i%2))<<(i/2) ||
          (m[i]->flags & (i%2 ? CL_MEM_WRITE_ONLY : CL_MEM_READ_ONLY))) goto end;
   }
   const struct media_image *in=&m[1]->image,*out=&m[0]->image;
   unsigned row=in->pitch ? m[3]->image.start/in->pitch : 0;
   if (in->width!=out->width || in->height!=out->height || in->id==out->id ||
       !out->pitch || !row || m[2]->image.start!=row*out->pitch ||
       global[0]!=16*((out->width+31)/32) || global[1]!=16*((out->height+31)/32)) goto end;
   const struct gpup_frame *a=&in->allocation->frame,*b=&out->allocation->frame;
   if (gpup_va_compute(ctx->display,in->id,a->prime,out->id,b->prime,false)) goto end;
   static const uint8_t code[]={
#include "hable.inc"
   };
   uintptr_t src=a->addr,dst=b->addr;
   const uint32_t direct[8]={0,0,0,0,src,src>>32,dst,dst>>32};
   uint32_t args[16]={out->width/2 | row<<16 | (k->program->chroma==3 ? 0x80000000u:0),
                      in->pitch,out->pitch};
   float x=k->peak;
   float norm=1.0f/((x*(0.15f*x+0.05f)+0.004f)/(x*(0.15f*x+0.5f)+0.06f)-1.0f/15.0f);
   if (!isfinite(norm)) goto end;
   memcpy(&args[3],&norm,sizeof norm);
   if (getenv("GPUP_TRACE_CL") && !k->calls)
      fprintf(stderr,"gpup CL Hable %ux%u peak %.3f\n",out->width,out->height,x);
   rc=compute_dispatch(&ctx->gpu,code,sizeof code,direct,args,out->height,src,dst) ||
      gpup_va_compute(ctx->display,in->id,a->prime,out->id,b->prime,true) ?
      CL_OUT_OF_RESOURCES : CL_SUCCESS;
   if (rc==CL_SUCCESS) k->calls++;
end:
   pthread_mutex_unlock(&ctx->lock);
   return rc ? rc : event_complete(q,CL_COMMAND_NDRANGE_KERNEL,evt);
}
