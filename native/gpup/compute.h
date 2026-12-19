// SPDX-License-Identifier: MIT
#pragma once
#include "compute_packet.h"

static int compute_dispatch(struct gpu *gpu, enum gpup_cs_program op,
                            uintptr_t src, uintptr_t dst, const uint32_t args[4],
                            unsigned groups) {
   if (gpu->failed || gpu->pending) return -1;
   const struct gpup_family *f=gpu->hw->family;
   unsigned words=gpup_build_kernel(f->binary,f->verx10,op,gpu->mem,gpu->span,
                                    src,dst,args,groups);
   return words ? run_hw(gpu,words) : -1;
}

// The second argument is a distinct shared output, never a decode reference.
static int compute_plane(struct gpu *gpu, uintptr_t src, uintptr_t dst,
                         const uint32_t args[4], unsigned groups) {
   return compute_dispatch(gpu,GPUP_CS_PLANE,src,dst,args,groups);
}

int gpup_compute_square(int fd, const float input[64], float output[64]) {
   struct gpu gpu = {.fd=-1};
   if (!input || !output || init_hw(&gpu,fd,CS_SLOT,GPUP_COMPUTE)) return -1;
   uint8_t *p = gpu.mem;
   uintptr_t base=(uintptr_t)p, src=base+SRC, dst=base+DST;
   memcpy(p+SRC,input,64*sizeof(float));
   memset(p+DST,0xa5,UNIT);
   const uint32_t args[4]={64,0,0,64};
   int rc=compute_dispatch(&gpu,GPUP_CS_SQUARE,src,dst,args,1);
   if (!rc) {
      memcpy(output,p+DST,64*sizeof(float));
      for (unsigned i=64*sizeof(float);i<UNIT;i++)
         if (p[DST+i]!=0xa5) rc=-1;
   }
   return shutdown_hw(&gpu) | rc;
}
