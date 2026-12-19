// SPDX-License-Identifier: MIT
// Program, queue, buffer and event operations shared by the OpenCL entry points.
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
   size_t lengths[16];
   size_t total=0;
   for (unsigned i=0;i<n;i++) {
      if (!src[i]) return result(NULL,err,CL_INVALID_VALUE);
      size_t bytes=sizes && sizes[i] ? sizes[i] : strlen(src[i]);
      if (bytes>1024*1024-total) return result(NULL,err,CL_INVALID_VALUE);
      if (bytes && !src[i][bytes-1]) bytes--;
      if (memchr(src[i],0,bytes)) return result(NULL,err,CL_INVALID_VALUE);
      lengths[i]=bytes;
      total+=bytes;
   }
   cl_program p=calloc(1,sizeof *p);
   if (!p) return result(NULL,err,CL_OUT_OF_HOST_MEMORY);
   p->table=&dispatch; p->ctx=c; retain_context(c);
   atomic_init(&p->refs,1);
   atomic_init(&p->attached,0);
   p->source=malloc(total+1);
   if (!p->source) { release_program(p); return result(NULL,err,CL_OUT_OF_HOST_MEMORY); }
   for (unsigned i=0;i<n;i++) {
      size_t bytes=lengths[i];
      memcpy(p->source+p->bytes,src[i],bytes);
      p->bytes+=bytes;
   }
   p->source[total]=0;
   p->status=CL_BUILD_NONE;
   return result(p,err,CL_SUCCESS);
}
static cl_int build_program(cl_program p,cl_uint n,const cl_device_id *list,const char *opts,
                            void (*cb)(cl_program,void*),void *data) {
   if (!p) return CL_INVALID_PROGRAM;
   if (n && (n!=1 || !list || *list!=&device)) return CL_INVALID_DEVICE;
   if (!p->source) return CL_INVALID_OPERATION;
   if ((!cb && data) || (!n && list)) return CL_INVALID_VALUE;
   if (!jit_options(opts)) return CL_INVALID_BUILD_OPTIONS;
   const char *compiler=jit_compiler();
   if (!compiler) return CL_COMPILER_NOT_AVAILABLE;
   pthread_mutex_lock(&p->ctx->lock);
   if (atomic_load(&p->attached) || p->status==CL_BUILD_IN_PROGRESS) {
      pthread_mutex_unlock(&p->ctx->lock);
      return CL_INVALID_OPERATION;
   }
   strcpy(p->options,opts?opts:"");
   p->log[0]=0;
   p->status=CL_BUILD_IN_PROGRESS;
   free_module(p->module);
   p->module=NULL;
   pthread_mutex_unlock(&p->ctx->lock);

   uint64_t start=monotonic_us();
   char log[JIT_LOG]={0};
   struct jit_module *m=calloc(1,sizeof *m);
   const struct gpup_backend *hw=p->ctx->gpu.hw;
   bool ok=m && jit_compile(m,hw->family->verx10,compiler,hw->compiler_device,
                            p->source,p->bytes,p->options,log);
   pthread_mutex_lock(&p->ctx->lock);
   if (ok) p->module=m;
   else free_module(m);
   memcpy(p->log,log,sizeof log);
   p->status=ok?CL_BUILD_SUCCESS:CL_BUILD_ERROR;
   pthread_mutex_unlock(&p->ctx->lock);
   if (getenv("GPUP_TRACE_CL"))
      fprintf(stderr,"gpup CL build ocloc %s %.1f ms\n",ok?"completed":"failed",(monotonic_us()-start)/1000.);
   if (cb) cb(p,data);
   return ok || cb ? CL_SUCCESS : CL_BUILD_PROGRAM_FAILURE;
}
static cl_int build_info_locked(cl_program p,cl_device_id d,cl_program_build_info id,
                         size_t cap,void *out,size_t *len) {
   if (!p) return CL_INVALID_PROGRAM;
   if (d!=&device) return CL_INVALID_DEVICE;
   switch (id) {
   case CL_PROGRAM_BUILD_STATUS: VALUE(cl_build_status,p->status);
   case CL_PROGRAM_BUILD_LOG: return info(cap,out,len,p->log,strlen(p->log)+1);
   case CL_PROGRAM_BUILD_OPTIONS: return info(cap,out,len,p->options,strlen(p->options)+1);
   case CL_PROGRAM_BINARY_TYPE: VALUE(cl_program_binary_type,p->status==CL_BUILD_SUCCESS?
                                      CL_PROGRAM_BINARY_TYPE_EXECUTABLE:CL_PROGRAM_BINARY_TYPE_NONE);
   default: return CL_INVALID_VALUE;
   }
}
static cl_int program_info_locked(cl_program p,cl_program_info id,size_t cap,void *out,size_t *len) {
   if (!p) return CL_INVALID_PROGRAM;
   switch (id) {
   case CL_PROGRAM_REFERENCE_COUNT: VALUE(cl_uint,atomic_load(&p->refs));
   case CL_PROGRAM_CONTEXT: VALUE(cl_context,p->ctx);
   case CL_PROGRAM_NUM_DEVICES: VALUE(cl_uint,1);
   case CL_PROGRAM_DEVICES: VALUE(cl_device_id,&device);
   case CL_PROGRAM_SOURCE: return info(cap,out,len,p->source?p->source:"",p->bytes+1);
   case CL_PROGRAM_NUM_KERNELS:
   case CL_PROGRAM_KERNEL_NAMES: {
      if (p->source && p->status!=CL_BUILD_SUCCESS) return CL_INVALID_PROGRAM_EXECUTABLE;
      if (id==CL_PROGRAM_NUM_KERNELS) VALUE(size_t,p->module?p->module->count:1);
      if (!p->source) STRING(BUILTIN);
      char names[JIT_KERNELS*128]={0};
      for (unsigned i=0;i<p->module->count;i++) {
         if (i) strcat(names,";");
         strcat(names,p->module->kernels[i].name);
      }
      return info(cap,out,len,names,strlen(names)+1);
   }
   default: return CL_INVALID_VALUE;
   }
}
static cl_int kernel_info(cl_kernel k,cl_kernel_info id,size_t cap,void *out,size_t *len) {
   if (!k) return CL_INVALID_KERNEL;
   switch (id) {
   case CL_KERNEL_CONTEXT: VALUE(cl_context,k->program->ctx);
   case CL_KERNEL_PROGRAM: VALUE(cl_program,k->program);
   case CL_KERNEL_NUM_ARGS: VALUE(cl_uint,k->jit?k->jit->nargs:6);
   case CL_KERNEL_REFERENCE_COUNT: VALUE(cl_uint,atomic_load(&k->refs));
   case CL_KERNEL_FUNCTION_NAME: {
      const char *name=k->jit?k->jit->name:BUILTIN;
      return info(cap,out,len,name,strlen(name)+1);
   }
   default: return CL_INVALID_VALUE;
   }
}
static cl_int group_info(cl_kernel k,cl_device_id d,cl_kernel_work_group_info id,
                         size_t cap,void *out,size_t *len) {
   if (!k) return CL_INVALID_KERNEL;
   if (d && d!=&device) return CL_INVALID_DEVICE;
   switch (id) {
   case CL_KERNEL_WORK_GROUP_SIZE: VALUE(size_t,k->jit?32*k->jit->simd:1024);
   case CL_KERNEL_PREFERRED_WORK_GROUP_SIZE_MULTIPLE: VALUE(size_t,k->jit?k->jit->simd:32);
   case CL_KERNEL_COMPILE_WORK_GROUP_SIZE: {
      size_t req[3]={1024,1,1};
      if (k->jit) for (unsigned i=0;i<3;i++) req[i]=k->jit->required[i];
      return info(cap,out,len,req,sizeof req);
   }
   case CL_KERNEL_LOCAL_MEM_SIZE: VALUE(cl_ulong,k->jit?k->jit->slm:0);
   case CL_KERNEL_PRIVATE_MEM_SIZE: VALUE(cl_ulong,0);
   default: return CL_INVALID_VALUE;
   }
}

static cl_int build_info(cl_program p,cl_device_id d,cl_program_build_info id,size_t cap,void *out,size_t *len) {
   if (!p) return CL_INVALID_PROGRAM;
   pthread_mutex_lock(&p->ctx->lock);
   cl_int rc=build_info_locked(p,d,id,cap,out,len);
   pthread_mutex_unlock(&p->ctx->lock);
   return rc;
}

static cl_int program_info(cl_program p,cl_program_info id,size_t cap,void *out,size_t *len) {
   if (!p) return CL_INVALID_PROGRAM;
   pthread_mutex_lock(&p->ctx->lock);
   cl_int rc=program_info_locked(p,id,cap,out,len);
   pthread_mutex_unlock(&p->ctx->lock);
   return rc;
}
