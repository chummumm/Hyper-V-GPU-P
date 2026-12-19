// SPDX-License-Identifier: MIT
// Marshal the compiler-described payload into the compute queue. The caller
// holds ctx->lock until the device has signalled completion.
#pragma once

static cl_int jit_set(cl_kernel k,cl_uint i,size_t bytes,const void *arg) {
   const struct jit_kernel *j=k->jit;
   if (i>=j->nargs) return CL_INVALID_ARG_INDEX;
   if (!arg) return CL_INVALID_ARG_VALUE;
   for (unsigned n=0;n<j->count;n++) {
      const struct jit_field *f=j->field+n;
      if (f->index!=i) continue;
      if (bytes!=f->size) return CL_INVALID_ARG_SIZE;
      if (f->kind!=JIT_VALUE) {
         cl_mem m;
         memcpy(&m,arg,sizeof m);
         cl_context ctx=k->program->ctx;
         pthread_mutex_lock(&ctx->lock);
         bool valid=member(ctx,m) && !!m->image.allocation==(f->kind!=JIT_POINTER);
         pthread_mutex_unlock(&ctx->lock);
         if (!valid) return CL_INVALID_MEM_OBJECT;
      }
      memcpy(k->payload+f->offset,arg,bytes);
      k->set|=1u<<i;
      return CL_SUCCESS;
   }
   return CL_INVALID_ARG_INDEX;
}

struct jit_grid {
   uint32_t global[3],local[3],groups[3],offset[3];
};
static cl_int jit_grid(const struct jit_kernel *j,struct jit_grid *g,unsigned dims,
                       const size_t *off,const size_t *global,const size_t *local) {
   if (!dims || dims>3) return CL_INVALID_WORK_DIMENSION;
   if (!global) return CL_INVALID_GLOBAL_WORK_SIZE;
   unsigned items=1;
   for (unsigned d=0;d<3;d++) {
      size_t n=d<dims?global[d]:1, start=d<dims && off?off[d]:0;
      if (!n || n>UINT32_MAX) return CL_INVALID_GLOBAL_WORK_SIZE;
      if (start>UINT32_MAX-n) return CL_INVALID_GLOBAL_OFFSET;
      size_t l=local ? (d<dims ? local[d]:1) : j->required[d];
      if (!local && !l) {
         l=d?1:256;
         while (n%l) l/=2;
      }
      // HW generates XYZ local IDs. Only the fastest two dimensions have
      // a power-of-two restriction, but keep all three uniform here.
      if (!l || l>1024/items || (l&(l-1)) || n%l ||
          (j->required[d] && l!=j->required[d])) return CL_INVALID_WORK_GROUP_SIZE;
      items*=l;
      g->local[d]=l; g->global[d]=n; g->groups[d]=n/l; g->offset[d]=start;
   }
   return items>32*j->simd ? CL_INVALID_WORK_GROUP_SIZE : CL_SUCCESS;
}

static void jit_surface(uint8_t *state,const struct media_image *img,unsigned ver) {
   bool wide=(img->pixel>>img->plane)==2;
   // TileMode 3 means Y on Xe-LP and Tile4 on later graphics IP.
   // External media retains the original LPG policy. Xe2+ uses MOCS 1.
   unsigned format=wide?(img->plane?0xcc:0x10a):(img->plane?0x106:0x140);
   uintptr_t addr=img->allocation->frame.addr+img->start;
   uint32_t surface[16]={
      [0]=(1u<<29)|(format<<18)|(1u<<16)|(1u<<14)|(3u<<12),
      [1]=(ver>=200?2u:6u)<<24,[2]=(img->width-1)|((img->height-1)<<16),[3]=img->pitch-1,
      [7]=(4u<<25)|((img->plane?5u:0u)<<22)|(1u<<16),
      [8]=addr,[9]=addr>>32
   };
   memcpy(state,surface,sizeof surface);
}
static cl_int jit_run(cl_command_queue q,cl_kernel k,unsigned dims,const struct jit_grid *g) {
   const struct jit_kernel *j=k->jit;
   struct gpu *gpu=&q->ctx->gpu;
   if (gpu->failed || gpu->pending) return CL_OUT_OF_RESOURCES;
   if (k->set!=(1u<<j->nargs)-1) return CL_INVALID_KERNEL_ARGS;
   unsigned ver=gpu->hw->family->verx10;
   uint8_t data[sizeof k->payload];
   memcpy(data,k->payload,sizeof data);
   if (j->sampler) {
      // One unnormalized nearest clamp-to-edge sampler at DYN. On Xe-LP
      // the descriptor points there directly with no payload argument.
      const uint32_t sampler[4]={0,0,0,(1u<<10)|(2u<<6)|(2u<<3)|2u};
      memcpy(gpu->mem+DYN,sampler,sizeof sampler);
   }
   if (j->binding_count) memset(gpu->mem+SURF,0,j->binding_count*4);
   const struct media_image *images[2]={0};
   unsigned planes[2]={0};
   for (unsigned n=0;n<j->count;n++) {
      const struct jit_field *f=j->field+n;
      void *out=data+f->offset;
      switch (f->kind) {
      case JIT_INDIRECT: case JIT_SCRATCH:
         // Filled by the Xe3P walker. Spilling kernels are rejected.
         memset(out,0,8);
         break;
      case JIT_VALUE: break;
      case JIT_OFFSET: memcpy(out,g->offset,12); break;
      case JIT_LOCAL: memcpy(out,g->local,12); break;
      case JIT_GLOBAL: memcpy(out,g->global,12); break;
      case JIT_GROUPS: memcpy(out,g->groups,12); break;
      case JIT_DIM: memcpy(out,&dims,4); break;
      case JIT_CONST: {
         const struct jit_module *m=k->program->module;
         if (!m->const_size) return CL_INVALID_PROGRAM_EXECUTABLE;
         uintptr_t addr=(uintptr_t)gpu->mem+SRC;
         memcpy(gpu->mem+SRC,m->constants,m->const_size);
         memcpy(out,&addr,8);
         break;
      }
      case JIT_SAMPLER: {
         uint64_t sampler=ver>=350?(uintptr_t)(gpu->mem+DYN):0;
         memcpy(out,&sampler,8);
         break;
      }
      case JIT_POINTER:
      case JIT_INPUT:
      case JIT_OUTPUT: {
         cl_mem m;
         memcpy(&m,out,sizeof m);
         if (!member(q->ctx,m) || !m->acquired || m->mapped) return CL_INVALID_MEM_OBJECT;
         if (f->kind==JIT_POINTER) {
            if (m->external || !m->frame.addr) return CL_INVALID_MEM_OBJECT;
            memcpy(out,&m->frame.addr,8);
            break;
         }
         unsigned dst=f->kind==JIT_OUTPUT;
         const struct media_image *img=&m->image;
         if (!img->allocation || (m->flags & (dst?CL_MEM_READ_ONLY:CL_MEM_WRITE_ONLY)) ||
             (img->pixel>>img->plane)!=(dst?1u:2u) ||
             (images[dst] && images[dst]->allocation!=img->allocation) ||
             (planes[dst] & (1u<<img->plane))) return CL_INVALID_MEM_OBJECT;
         planes[dst]|=1u<<img->plane;
         if (!img->plane) images[dst]=img;
         else if (!images[dst]) images[dst]=img;
         uint64_t offset=256+64*f->index;
         uint8_t *state=gpu->mem+SURF+offset;
         jit_surface(state,img,ver);
         if (f->stateful) {
            uint32_t slot=j->bti[f->index]-1;
            ((uint32_t *)(gpu->mem+SURF))[slot]=(uint32_t)offset;
         } else {
            if (ver>=350) offset=(uintptr_t)state;
            memcpy(out,&offset,8);
         }
         break;
      }
      }
   }
   const struct media_image *a=images[0],*b=images[1];
   if (a || b) {
      if (planes[0]!=3 || planes[1]!=3 || !q->ctx->display || a->id==b->id ||
          a->width!=b->width || a->height!=b->height ||
          gpup_va_compute(q->ctx->display,a->id,a->allocation->frame.prime,
                          b->id,b->allocation->frame.prime,false)) return CL_INVALID_KERNEL_ARGS;
   }
   // Keep the instruction prefetch inside the mapped region. Zero the tail
   // on reuse. Inline bytes occupy the first GRF, the rest is 64B aligned.
   memcpy(gpu->mem+KERNEL,j->isa,j->length);
   memset(gpu->mem+KERNEL+j->length,0,4096);
   gpup_walk_fn walk=gpup_walker(gpu->hw->family->verx10);
   struct gpup_dispatch dispatch={
      .mem=gpu->mem, .span=gpu->span, .payload=data, .bytes=j->payload,
      .simd=j->simd, .grfs=j->grfs, .slm=j->slm, .barriers=j->barriers,
      .id_bytes=j->id_bytes, .sampler=j->sampler, .bindings=j->binding_count,
   };
   memcpy(dispatch.local,g->local,sizeof dispatch.local);
   memcpy(dispatch.groups,g->groups,sizeof dispatch.groups);
   unsigned words=walk?walk(&dispatch):0;
   if (!words || run_hw(gpu,words))
      return CL_OUT_OF_RESOURCES;
   if (a && gpup_va_compute(q->ctx->display,a->id,a->allocation->frame.prime,
                            b->id,b->allocation->frame.prime,true)) return CL_OUT_OF_RESOURCES;
   k->calls++;
   return CL_SUCCESS;
}
static cl_int jit_enqueue(cl_command_queue q,cl_kernel k,unsigned dims,const size_t *offset,
                          const size_t *global,const size_t *local,cl_uint nw,
                          const cl_event *wait,cl_event *evt) {
   if (q->ctx!=k->program->ctx) return CL_INVALID_CONTEXT;
   if ((nw || wait) && event_wait(nw,wait)) return CL_INVALID_EVENT_WAIT_LIST;
   for (cl_uint i=0;i<nw;i++) if (wait[i]->queue->ctx!=q->ctx) return CL_INVALID_CONTEXT;
   struct jit_grid grid;
   cl_int rc=jit_grid(k->jit,&grid,dims,offset,global,local);
   if (rc) return rc;
   pthread_mutex_lock(&q->ctx->lock);
   rc=jit_run(q,k,dims,&grid);
   pthread_mutex_unlock(&q->ctx->lock);
   return rc ? rc : event_complete(q,CL_COMMAND_NDRANGE_KERNEL,evt);
}
