// SPDX-License-Identifier: MIT
// Fixed Xe-LPG walker, adapted from IGT 2.0 lib/intel_compute.c.
// Copyright © 2022-2023 Intel Corporation. See IGT-NOTICES.txt.
// A single in-order queue owns the walker and its completion marker.
#pragma once
enum { SRC = UNIT, DST = 2*UNIT, SURF = 3*UNIT, BIND = 4*UNIT,
       DYN = 5*UNIT, PARAM = 6*UNIT, KERNEL = 7*UNIT };

static int compute_walk(struct gpu *gpu,const void *direct,unsigned data_len,
                        const uint32_t groups[3],const uint32_t local[3],
                        unsigned simd,bool local_ids,bool sampler,unsigned slm,unsigned barriers) {
   uint8_t *p=gpu->mem;
   uintptr_t base=(uintptr_t)p, surf=base+SURF, dyn=base+DYN;
   uintptr_t post=base+gpu->span-UNIT;
   unsigned width=simd==32 ? 2u : simd==16 ? 1u : 0u;
   unsigned items=local[0]*local[1]*local[2];
   // Xe-HPG encodes SLM in powers of two, starting at one KiB.
   unsigned slm_size=0;
   for (unsigned n=0;n<slm;n=n?2*n:1024) slm_size++;
   const uint32_t state[] = {
      0x69040302, 0x61050000, 0x80000000,               // GPGPU, compute mode
      0x72000004, 0, 0, 0x03808800, 0, 0,               // CFE
      0x61010014, base|0x21,base>>32,0x28000,           // state base address
      surf|0x21,surf>>32,dyn|0x21,dyn>>32,0,0,base|0x21,base>>32,
      gpu->span+1,UNIT+1,0,gpu->span+1,surf|0x21,surf>>32,0x7fbf,dyn|0x21,dyn>>32,UNIT,
      0x79190002,surf|2,surf>>32,2*UNIT                  // binding table pool
   };
   uint32_t walker[39] = {
      [0]=0x72080025,[2]=data_len,[3]=PARAM,
      [4]=(width<<30)|(width<<17)|(1u<<25)|(local_ids ? 0x3c000000 : 0),
      [5]=UINT32_MAX>>((32-(items%simd ? items%simd : simd))&31),
      [6]=(local[0]-1)|((local[1]-1)<<10)|((local[2]-1)<<20),
      [7]=groups[0],[8]=groups[1],[9]=groups[2],[18]=KERNEL,
      [21]=sampler ? 4 : 0,[22]=0x10080,[23]=0x0c000000 | (barriers<<28) | (slm_size<<16) | ((items+simd-1)/simd),
      [24]=slm ? 0 : 8,
      [26]=0x1087,[27]=post,[28]=post>>32
   };
   memcpy(walker+31, direct, 32);
   memcpy(p,state,sizeof state);
   memcpy(p+sizeof state,walker,sizeof walker);
   return run_hw(gpu,(sizeof state+sizeof walker)/4);
}

static int compute_dispatch(struct gpu *gpu, const uint8_t *isa, size_t bytes,
                            const uint32_t direct[8], const uint32_t args[16],
                            unsigned groups, uintptr_t src, uintptr_t dst) {
   if (!groups || bytes > UNIT || gpu->failed || gpu->pending) return -1;
   uint8_t *p = gpu->mem;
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
   return compute_walk(gpu,direct,64,(uint32_t[]){groups,1,1},(uint32_t[]){1024,1,1},32,true,false,0,0);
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
   if (!input || !output || init_hw(&gpu, fd, 9*UNIT, GPUP_COMPUTE)) return -1;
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
