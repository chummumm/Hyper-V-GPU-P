// SPDX-License-Identifier: MIT
// The generated image is shared by scaling, OpenCL and the compute probe.
#include <string.h>
#include "compute_packet.h"

struct gpup_code {
   const uint8_t *isa;
   unsigned size, simd, local, grfs, id_bytes, ver;
};
#include "compute_programs.inc"

unsigned gpup_build_kernel(enum gpup_compute_binary target, unsigned ver,
                           enum gpup_cs_program op, uint8_t *p, unsigned span,
                           uintptr_t src, uintptr_t dst, const uint32_t args[4],
                           unsigned groups) {
   if ((unsigned)target>=GPUP_BIN_COUNT || (unsigned)op>=GPUP_CS_COUNT ||
       !p || (uintptr_t)p%CS_UNIT || span<CS_SLOT || span%CS_UNIT ||
       !args || !groups || !src || !dst) return 0;

   const struct gpup_code *code=&programs[target][op];
   gpup_walk_fn walk=gpup_walker(ver);
   if (!walk || !code->isa || ver!=code->ver || code->size>CS_UNIT) return 0;

   memcpy(p+KERNEL,code->isa,code->size);
   memset(p+KERNEL+code->size,0,4096);
   // Xe-LP consumes global offsets, local size and enqueued local size as
   // part of the cross-thread payload. Xe3P has 64 inline bytes and two
   // implicit pointers. The other walkers use 32 inline bytes.
   uint32_t data[20]={0};
   unsigned ptr=ver==120?12:ver>=350?8:4;
   if (ver==120) {
      data[3]=data[8]=code->local;
      data[4]=data[5]=data[9]=data[10]=1;
   }
   data[ptr]=src; data[ptr+1]=src>>32;
   data[ptr+2]=dst; data[ptr+3]=dst>>32;
   memcpy(data+ptr+4,args,16);
   if (ver==125) {
      // Retain the exercised Xe-LPG binding table alongside A64 arguments.
      for (unsigned i=0; i<2; i++) {
         uintptr_t addr=i?dst:src;
         const uint32_t entry[16]={0x87fdc000,0x06000000,0x001f007f,0,0,0x2000,0,0,addr,addr>>32};
         memcpy(p+BIND+i*64,entry,sizeof entry);
      }
      const uint32_t table[2]={BIND-SURF,BIND-SURF+64};
      memcpy(p+BIND+128,table,sizeof table);
      memcpy(p+SURF,p+BIND,192);
   }
   const struct gpup_dispatch dispatch={
      .mem=p, .span=span, .payload=(const uint8_t *)data, .bytes=(ptr+8)*4,
      .simd=code->simd, .grfs=code->grfs, .id_bytes=code->id_bytes,
      .groups={groups,1,1}, .local={code->local,1,1}
   };
   return walk(&dispatch);
}
