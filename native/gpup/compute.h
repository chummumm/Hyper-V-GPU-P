// SPDX-License-Identifier: MIT
// Fixed Xe-LPG walker, adapted from IGT 2.0 lib/intel_compute.c.
// Copyright © 2022-2023 Intel Corporation. See IGT-NOTICES.txt.
// A single in-order queue owns the walker and its completion marker.
#pragma once
enum { SRC = UNIT, DST = 2*UNIT, SURF = 3*UNIT, BIND = 4*UNIT,
       DYN = 5*UNIT, PARAM = 6*UNIT, KERNEL = 7*UNIT, POST = 8*UNIT };

static int compute_dispatch(struct gpu *gpu, const uint8_t *isa, size_t bytes,
                            const uint32_t direct[8], const uint32_t args[16],
                            unsigned groups, uintptr_t src, uintptr_t dst) {
   if (!groups || bytes > UNIT || gpu->failed || gpu->pending) return -1;
   uint8_t *p = gpu->mem;
   uintptr_t base = (uintptr_t)p, surf = base+SURF, dyn = base+DYN;
   memcpy(p + KERNEL, isa, bytes);
   memcpy(p + PARAM, args, 64);
   for (unsigned i=0; i<2; i++) {
      uintptr_t ptr=i?dst:src;
      const uint32_t entry[16]={0x87fdc000,0x06000000,0x001f007f,0,0,0x2000,0,0,ptr,ptr>>32};
      memcpy(p + BIND + i*64, entry, sizeof entry);
   }
   const uint32_t table[2]={BIND-SURF,BIND-SURF+64};
   memcpy(p+BIND+128,table,sizeof table);
   memcpy(p+SURF,p+BIND,192);
   const uint32_t state[] = {
      0x69040302, 0x61050000, 0x80000000,               // GPGPU, compute mode
      0x72000004, 0, 0, 0x03808800, 0, 0,               // CFE
      0x61010014, base|0x21,base>>32,0x28000,           // state base address
      surf|0x21,surf>>32,dyn|0x21,dyn>>32,0,0,base|0x21,base>>32,
      9*UNIT+1,UNIT+1,0,9*UNIT+1,surf|0x21,surf>>32,0x7fbf,dyn|0x21,dyn>>32,UNIT,
      0x79190002,surf|2,surf>>32,2*UNIT                  // binding table pool
   };
   uint32_t walker[39] = {
      [0]=0x72080025,[2]=64,[3]=PARAM,[4]=0xbe040000,[5]=UINT32_MAX,[6]=1023,
      [7]=groups,[8]=1,[9]=1,[18]=KERNEL,[22]=0x10080,[23]=0x0c000020,[24]=8,
      [26]=0x1087,[27]=base+POST,[28]=(base+POST)>>32
   };
   memcpy(walker+31, direct, 32);
   memcpy(p,state,sizeof state);
   memcpy(p+sizeof state,walker,sizeof walker);
   return run_hw(gpu,(sizeof state+sizeof walker)/4);
}

// The second argument is a distinct shared output, never a decode reference.
static int compute_plane(struct gpu *gpu, uintptr_t src, uintptr_t dst,
                         const uint32_t args[4], unsigned groups) {
   static const uint8_t isa[] = {
#include "plane.inc"
   };
   const uint32_t direct[8] = {0,0,0,0,src,src>>32,dst,dst>>32};
   const uint32_t indirect[16] = {args[0],args[1],args[2],args[3]};
   return compute_dispatch(gpu, isa, sizeof isa, direct, indirect, groups, src, dst);
}

int gpup_compute_square(int fd, const float input[64], float output[64]) {
   static const uint8_t isa[] = {
#include "square.inc"
   };
   struct gpu gpu = {.fd=-1};
   if (!input || !output || init_hw(&gpu, fd, 9*UNIT, 5)) return -1;
   uint8_t *p = gpu.mem;
   uintptr_t base=(uintptr_t)p, src=base+SRC, dst=base+DST;
   memcpy(p + SRC, input, 64*sizeof(float));
   memset(p + DST, 0xa5, UNIT);
   const uint32_t direct[8] = {0,0,0,1024,1,1};
   const uint32_t args[16] = {src,src>>32,dst,dst>>32,64,0,0,0,1024,1,1};
   int rc = compute_dispatch(&gpu, isa, sizeof isa, direct, args, 1, src, dst);
   if (!rc) {
      memcpy(output,p+DST,64*sizeof(float));
      for (unsigned i=64*sizeof(float);i<UNIT;i++)
         if (p[DST+i]!=0xa5) rc=-1;
   }
   return shutdown_hw(&gpu) | rc;
}
