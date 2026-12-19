// SPDX-License-Identifier: MIT
// Fake one adapter and its WDDM node metadata. No device is opened.
#pragma once
static unsigned device = 0x46d1, closes, nctx, nsubmit, lookups;
static bool new_kernel = true, missing_compute;
static struct gpup_metadata nodes[GPUP_NODE_LIMIT];
static unsigned kind(unsigned i) {
   struct gpup_node_info data;
   memcpy(&data, &nodes[i], sizeof data);
   return gpup_engine(gpup_profile_for(0x8086,device), i, &data);
}
static int fake_ioctl(int fd, unsigned long op, ...) {
   assert(fd == 27);
   va_list args;
   va_start(args,op);
   if (op == DRM_IOCTL_GPUP_INFO) {
      *va_arg(args,struct gpup_info *) = (struct gpup_info){
         .abi=GPUP_ABI,.flags=GPUP_CAP_REQUIRED|(new_kernel ? GPUP_CAP_XE_ROUTES : 0)};
      va_end(args);
      return 0;
   }
   if (op == DRM_IOCTL_GPUP_HEALTH) {
      *va_arg(args,struct gpup_health *)=(struct gpup_health){.abi=GPUP_ABI,.limit_bytes=1ull<<30};
      va_end(args);
      return 0;
   }
   assert(op == DRM_IOCTL_GPUP_SUBMIT);
   struct gpup_request *r = va_arg(args,struct gpup_request *);
   va_end(args);
   void *payload = (void *)(uintptr_t)r->payload;
   switch (r->operation) {
   case GPUP_OP_ENUMADAPTERS3: {
      struct d3dkmt_enumadapters3 *e = payload;
      e->adapter_count=1;
      ((struct d3dkmt_adapterinfo *)(uintptr_t)e->adapters)->adapter_handle.v=4;
      return 0;
   }
   case GPUP_OP_CLOSEADAPTER: closes++; return 0;
   case GPUP_OP_QUERYADAPTERINFO: {
      struct d3dkmt_queryadapterinfo *q = payload;
      void *dst=(void *)(uintptr_t)q->private_data;
      if (q->type == 31) {
         uint32_t ids[7]={0,0x8086,device};
         memcpy(dst,ids,sizeof ids);
      } else if (q->type == 25) {
         unsigned i=((struct gpup_metadata *)dst)->ordinal;
         assert(i<GPUP_NODE_LIMIT);
         lookups++;
         if ((!nodes[i].gpu_mmu && !nodes[i].io_mmu) || (i==9 && missing_compute)) {
            errno=EINVAL;
            return -1;
         }
         memcpy(dst,nodes+i,sizeof nodes[i]);
      } else {
         assert(q->type == 49 || q->type == 13);
         errno=EOPNOTSUPP;
         return -1;
      }
      return 0;
   }
   case GPUP_OP_CREATECONTEXTVIRTUAL: {
      struct d3dkmt_createcontextvirtual *c=payload;
      assert(c->node_ordinal < GPUP_NODE_LIMIT);
      assert(gpup_context_ok((void *)(uintptr_t)c->priv_drv_data,c->priv_drv_data_size,
                             kind(c->node_ordinal),getpid()));
      c->context.v=1+c->node_ordinal;
      nctx++;
      return 0;
   }
   case GPUP_OP_SUBMITCOMMAND: {
      struct d3dkmt_submitcommand *s=payload;
      unsigned node=s->broadcast_context[0].v-1;
      assert(node < GPUP_NODE_LIMIT && gpup_header_ok((void *)(uintptr_t)s->priv_drv_data,
             s->priv_drv_data_size,kind(node),s->command_buffer,s->command_length));
      nsubmit++;
      return 0;
   }
   default: assert(0); return -1;
   }
}

static void init_nodes(void) {
   const unsigned types[GPUP_NODE_LIMIT]={0,8,2,0,1,5,6,4,9,0,10,1,3,7,0};
   for (unsigned i=0;i<GPUP_NODE_LIMIT;i++)
      nodes[i]=(struct gpup_metadata){.ordinal=i,.engine=types[i],.gpu_mmu=1};
   memcpy(nodes[9].name,gpup_compute_name,sizeof gpup_compute_name);
   nodes[3].name[0]='G'; nodes[3].name[1]='S'; nodes[3].name[2]='C';
   nodes[4].gpu_mmu=0;
}
