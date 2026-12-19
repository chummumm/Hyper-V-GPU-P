// SPDX-License-Identifier: MIT
// Compile real OpenCL C with the same entry point as clBuildProgram. Inspect
// the bound image descriptors and walker. The kernel boundary is simulated.
#define _GNU_SOURCE
#include <stdarg.h>
#include <sys/ioctl.h>
static int mock_ioctl(int, unsigned long, ...);
#define ioctl mock_ioctl
#include "../../native/gpup/opencl.c"
#undef ioctl

static struct gpu *queue;
static unsigned submitted, shared;
static __u64 timeline;
static int mock_ioctl(int fd,unsigned long op,...) {
   assert(fd==27 && op==DRM_IOCTL_GPUP_SUBMIT);
   va_list a;
   va_start(a,op);
   struct gpup_request *r=va_arg(a,struct gpup_request *);
   va_end(a);
   assert(r->operation==GPUP_OP_SUBMITCOMMAND);
   struct d3dkmt_submitcommand *c=(void *)(uintptr_t)r->payload;
   assert(c->command_buffer==(uintptr_t)queue->mem && c->command_length<4096);
   uint32_t *dw=(void *)queue->mem;
   unsigned n=c->command_length/4;
   assert(dw[0]==0x69040302 && n>32);
   unsigned i=n-8;
   if (dw[i]!=0x7a000004) --i;
   assert(dw[i]==0x7a000004 && dw[i+4]==submitted+1);
   uint32_t *marker=(void *)(queue->mem+marker_offset(queue));
   marker[0]=++submitted;
   marker[1]=0x13579bdf;
   timeline=submitted;
   return 0;
}
VADriverContextP gpup_va_context(VADisplay d) { abort(); }
int gpup_va_compute(VADisplay d,VASurfaceID a,int in,VASurfaceID b,int out,bool after) {
   assert(d && a==1 && b==2 && in==3 && out==4 && after==(shared==1));
   shared++;
   return 0;
}

static const char source[]=
   "constant sampler_t s=CLK_NORMALIZED_COORDS_FALSE|CLK_ADDRESS_CLAMP_TO_EDGE|CLK_FILTER_NEAREST;\n"
   "kernel void tone(read_only image2d_t a,read_only image2d_t b,write_only image2d_t c,"
   "write_only image2d_t d,float gain){int2 p=(int2)(get_global_id(0),get_global_id(1));"
   "write_imagef(c,p,gain*read_imagef(a,s,p));"
   "if(!((p.x|p.y)&1))write_imagef(d,p/2,read_imagef(b,s,p/2));}\n"
   "kernel void cube(global uint *out){size_t x=get_global_id(0),y=get_global_id(1),z=get_global_id(2);"
   "out[(z*16+y)*16+x]=z*10000+y*100+x;}\n"
   "kernel void saxpy(global const float *a,global const float *b,global float *d,float k,uint n){"
   "size_t i=get_global_id(0); if(i<n) d[i]=a[i]*k+b[i]+7;}\n"
   "kernel void sums(global const float *a,global uint *b){local uint sum;"
   "if(!get_local_id(0))sum=0;barrier(CLK_LOCAL_MEM_FENCE);"
   "atomic_add(&sum,(uint)a[get_global_id(0)]);barrier(CLK_LOCAL_MEM_FENCE);"
   "if(!get_local_id(0))atomic_add(b+get_group_id(0),sum);}\n";

static void exercise(struct _cl_context *ctx,struct jit_module *m,unsigned idx) {
   struct jit_kernel *jit=&m->kernels[idx];
   unsigned ver=ctx->gpu.hw->family->verx10;
   bool image=!strcmp(jit->name,"tone");
   struct _cl_command_queue q={.ctx=ctx};
   struct _cl_program prog={.ctx=ctx,.module=m};
   struct _cl_kernel k={.program=&prog,.jit=jit};
   struct _cl_mem args[5]={0};
   struct media_allocation surfaces[2]={0};
   ctx->buffers=NULL;
   for (unsigned i=0;i<jit->nargs;i++) {
      bool value=(image && i==4) || (!strcmp(jit->name,"saxpy") && i>=3);
      if (value) {
         uint32_t param=16;
         assert(!jit_set(&k,i,4,&param));
         continue;
      }
      cl_mem arg=args+i;
      arg->ctx=ctx;
      arg->next=ctx->buffers;
      ctx->buffers=arg;
      arg->acquired=true;
      arg->frame.addr=(uintptr_t)(queue->mem+SRC+256*i);
      if (image) {
         unsigned plane=i%2, side=i/2, pixel=side?1:2;
         surfaces[side].frame.addr=UINT64_C(0x800000000)+side*0x2000000;
         surfaces[side].frame.prime=3+side;
         arg->image=(struct media_image){.allocation=surfaces+side,.id=1+side,.plane=plane,
            .width=128>>plane,.height=64>>plane,.pitch=128*pixel,.pixel=pixel<<plane,
            .start=plane*128*pixel*64};
      }
      assert(!jit_set(&k,i,sizeof arg,&arg));
   }
   const size_t global[]={128,64,16},local[]={8,8,4},offset[]={3,7,0};
   unsigned dim=image?2:!strcmp(jit->name,"cube")?3:1;
   struct jit_grid g;
   assert(!jit_grid(jit,&g,dim,offset,global,local));
   assert(!jit_run(&q,&k,dim,&g));
   assert(!memcmp(queue->mem+KERNEL,jit->isa,jit->length));
   const uint32_t *cmd=(const void *)queue->mem;
   if (ver==350) {
      unsigned off=0;
      while (off<700 && cmd[off]!=0x7220003e) off++;
      assert(off<700);
      const uint32_t *inline_data=cmd+off+32;
      assert((((uint64_t)inline_data[1]<<32)|inline_data[0])==(uintptr_t)(queue->mem+PARAM));
      for (unsigned i=0;i<jit->count;i++) {
         struct jit_field *f=jit->field+i;
         if (f->kind==JIT_OFFSET) assert(inline_data[f->offset/4]==3);
         if (f->kind>=JIT_SAMPLER) {
            uint64_t addr;
            const uint8_t *p=f->offset>=64 ? queue->mem+PARAM+f->offset-64 :
               (const uint8_t *)inline_data+f->offset;
            memcpy(&addr,p,8);
            assert(addr==(uintptr_t)queue->mem+
                   (f->kind==JIT_SAMPLER ? DYN : SURF+256+64*f->index));
         }
      }
   }
   if (image) {
      assert(shared==2 && jit->sampler && jit->binding_count==(ver==120?4:0));
      const uint32_t *surf=(const void *)(queue->mem+SURF);
      for (unsigned i=0;i<4;i++) {
         unsigned off=256+64*i;
         if (ver==120) assert(surf[jit->bti[i]-1]==off);
         const uint32_t *desc=surf+off/4;
         assert(desc[1]==(ver>=200?2u:6u)<<24);
         assert((((uint64_t)desc[9]<<32)|desc[8])==surfaces[i/2].frame.addr+args[i].image.start);
      }
   }
   ctx->buffers=NULL;
}

int main(int argc,char **argv) {
   assert(argc==3);
   const struct gpup_backend *hw=gpup_lookup(0x8086,strtoul(argv[2],NULL,16));
   struct jit_module *m=calloc(1,sizeof *m);
   char log[JIT_LOG]={0};
   assert(hw && m);
   if (!jit_compile(m,hw->family->verx10,argv[1],hw->compiler_device,source,sizeof source-1,"",log)) {
      fprintf(stderr,"JIT %04x: %.256s\n",hw->device,log);
      return 1;
   }
   struct _cl_context ctx={.lock=PTHREAD_MUTEX_INITIALIZER,.display=(void *)1};
   queue=&ctx.gpu;
   queue->hw=hw;
   queue->fd=27;
   queue->context.v=1;
   queue->role=queue->purpose=GPUP_COMPUTE;
   queue->fence.info.monitored_fence.fence_cpu_virtual_address=&timeline;
   queue->fence.info.monitored_fence.fence_gpu_virtual_address=UINT64_C(0x400000000);
   queue->mem=aligned_alloc(UNIT,CS_SLOT);
   assert(queue->mem && m->count==4);
   memset(queue->mem,0,CS_SLOT);
   queue->span=CS_SLOT;
   for (unsigned i=0;i<m->count;i++) exercise(&ctx,m,i);
   assert(submitted==4 && shared==2);
   free_module(m);
   free(queue->mem);
   pthread_mutex_destroy(&ctx.lock);
   printf("JIT %04x Gen%u: %u dispatches, VA pair, mock fence OK\n",
          hw->device,hw->family->verx10,submitted);
}
