// SPDX-License-Identifier: MIT
// Inspect command bytes, local IDs and the compiled code, without a DRM fd.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../native/gpup/compute_packet.h"
enum { UNIT=CS_UNIT };
#include "../../native/gpup/cl_zebin.h"

#define TARGET(chip, id, version) {GPUP_BIN_##chip,id,version},
static const struct { unsigned binary, pci, version; } targets[]={
   GPUP_INTEL_TARGETS(TARGET)
};
#undef TARGET
static const char *stems[]={"plane","tile","square","vpp"};

static void compare_zebin(const char *dir, unsigned i, unsigned kind, const uint8_t *isa) {
   char file[4096], log[JIT_LOG]={0};
   assert(snprintf(file,sizeof file,"%s/%s-%04x.bin",dir,stems[kind],targets[i].pci)<(int)sizeof file);
   FILE *in=fopen(file,"rb");
   assert(in && !fseek(in,0,SEEK_END));
   long n=ftell(in);
   assert(n>0 && n<1024*1024 && !fseek(in,0,SEEK_SET));
   struct jit_module *m=calloc(1,sizeof *m);
   assert(m && (m->elf=malloc(n)));
   assert(fread(m->elf,1,n,in)==(size_t)n && !fclose(in));
   unsigned ver=targets[i].version;
   if (!ze_read(m,n,ver,log)) {
      fprintf(stderr,"Gen%u/%s: %.160s\n",ver,stems[kind],log);
      abort();
   }
   const struct jit_kernel *k=&m->kernels[0];
   assert(m->count==1 && k->nargs==6 && k->length<=CS_UNIT);
   assert(k->payload==(ver==120?80u:ver==350?64u:48u) && k->simd==(kind==GPUP_CS_VPP?16u:32u));
   assert(!memcmp(isa,k->isa,k->length));
   struct jit_module wrong={.elf=m->elf};
   assert(!ze_read(&wrong,n,ver==120?125:120,log));
   free_module(m);
}

static void check_slot(unsigned i,unsigned kind,uint8_t *p,const char *dir) {
   const uintptr_t src=0x123456780000ul, dst=0x406000000ul;
   const uint32_t ptrs[]={(uint32_t)src,src>>32,(uint32_t)dst,dst>>32};
   const uint32_t args[]={53,79,123,913};
   unsigned ver=targets[i].version;
   unsigned n=gpup_build_kernel(targets[i].binary,ver,kind,p,CS_SLOT,src,dst,args,47);
   assert(n>30 && n<=1000);
   uint32_t *dw=(uint32_t *)p, *data=(uint32_t *)(p+PARAM);
   assert(dw[0]==0x69040302 && !dw[1024] && !dw[4096]);
   if (ver==120) {
      unsigned local=kind==GPUP_CS_VPP ? 256 : 1024;
      unsigned simd=kind==GPUP_CS_VPP ? 16 : 32;
      assert(dw[n-17]==0x7105000d);
      assert(data[3]==local && data[8]==local && data[4]==1 && data[9]==1);
      assert(!memcmp(data+12,ptrs,sizeof ptrs) && !memcmp(data+16,args,16));
      const uint16_t *ids=(void *)(data+24);
      for (unsigned j=0;j<local;j++) {
         const uint16_t *lane=ids+3*simd*(j/simd)+j%simd;
         assert(*lane==j && !lane[simd] && !lane[2*simd]);
      }
   } else if (ver==350) {
      const uint32_t *w=dw+n-64;
      assert(w[0]==0x7220003e && (w[-19]&(1u<<30)));
      assert(((uint64_t)w[20]<<32|w[19])==(uintptr_t)(p+KERNEL));
      assert(((uint64_t)w[33]<<32|w[32])==(uintptr_t)(p+PARAM));
      assert(!w[34] && !w[35] && !memcmp(w+40,ptrs,sizeof ptrs));
      assert(!memcmp(w+44,args,16));
   } else {
      unsigned size=ver==125?39:40;
      assert(dw[n-size]==0x72080000+size-2);
      assert(!memcmp(dw+n-4,ptrs,sizeof ptrs));
      assert(!memcmp(data,args,16));
      if (ver==125) {
         assert(dw[n-13]==0x1087 && dw[n-39+7]==47);
         assert(dw[n-39+18]==KERNEL && dw[n-39+22]==0x10080);
      } else {
         assert(dw[4]==0x610b0001 && dw[5]==(uint32_t)(uintptr_t)(p+BIND));
      }
   }
   assert(!gpup_build_kernel(targets[i].binary,ver==120?125:120,kind,p,CS_SLOT,src,dst,args,1));
   assert(!gpup_build_kernel(targets[i].binary,ver,kind,p,CS_SLOT-CS_UNIT,src,dst,args,1));
   if (dir) compare_zebin(dir,i,kind,p+KERNEL);
}

int main(int argc,char **argv) {
   uint8_t *slots=aligned_alloc(CS_UNIT,CS_SLOT*2+CS_UNIT);
   uint8_t *snapshot=malloc(CS_SLOT);
   assert(slots && snapshot && !gpup_walker(0) && !gpup_walker(201));
   memset(slots,0,2*CS_SLOT);
   memset(slots+2*CS_SLOT,0x69,CS_UNIT);
   for (unsigned i=0;i<GPUP_BIN_COUNT;i++) {
      for (unsigned op=0;op<GPUP_CS_COUNT;op++) {
         check_slot(i,op,slots,argc>1?argv[1]:NULL);
         memcpy(snapshot,slots,CS_SLOT);
         check_slot(i,(op+1)%GPUP_CS_COUNT,slots+CS_SLOT,NULL);
         assert(!memcmp(slots,snapshot,CS_SLOT));
         for (unsigned n=0;n<CS_UNIT;n++) assert(slots[2*CS_SLOT+n]==0x69);
      }
   }
   printf("xe-compute: %u commands, two slots, guards and local IDs%s ok\n",
          GPUP_BIN_COUNT*GPUP_CS_COUNT,argc>1?", ocloc zebins":"");
   free(slots);
   free(snapshot);
}
