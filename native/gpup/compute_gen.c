// SPDX-License-Identifier: MIT
// Xe compute command layouts. See IGT lib/intel_compute.c, Mesa
// genX_cmd_compute.c and genxml. Build separately for each graphics IP.
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "compute_packet.h"
#include <intel/genxml/gen_macros.h>

#define __gen_address_type uint64_t
#define __gen_user_data const struct gpup_dispatch
static inline uint64_t cs_address(const struct gpup_dispatch *d, void *where,
                                  uint64_t a, uint32_t flags) {
   assert(!a || (a >= (uintptr_t)d->mem && a-(uintptr_t)d->mem < d->span));
   return a | flags;
}
#define __gen_combine_address cs_address
#if GFX_VERx10 == 120
#include "gen120_compute_pack.h"
#elif GFX_VERx10 == 125
#include "gen125_compute_pack.h"
#elif GFX_VERx10 == 200
#include "gen200_compute_pack.h"
#elif GFX_VERx10 == 300
#include "gen300_compute_pack.h"
#elif GFX_VERx10 == 350
#include "gen350_compute_pack.h"
#else
#error Unsupported compute IP
#endif

#define CS_EMIT(cmd, v, ...) do { \
   struct GENX(cmd) v = { GENX(cmd##_header) }; \
   __VA_ARGS__; \
   assert(dw + GENX(cmd##_length) <= start + 1000); \
   GENX(cmd##_pack)(d,dw,&v); \
   dw += GENX(cmd##_length); \
} while (0)

#if GFX_VERx10 == 120
// Gen12 does not generate local IDs. The cross-thread block is followed by
// one set of three 32-byte-aligned arrays of 16-bit lane coordinates per
// hardware thread. Disabled lanes get zero IDs.
static unsigned lp_payload(const struct gpup_dispatch *d, unsigned threads) {
   const unsigned cross = (d->bytes+31)&~31u;
   unsigned stride = d->simd==32 ? 32 : 16;
   unsigned bytes = cross + d->id_bytes*threads;
   unsigned padded = (bytes+63)&~63u;
   uint8_t *mem = d->mem + PARAM;
   memset(mem,0,padded);
   memcpy(mem,d->payload,d->bytes);
   if (d->id_bytes) {
      for (unsigned i=0; i<d->local[0]*d->local[1]*d->local[2]; ++i) {
         uint16_t *ids = (void *)(mem + cross + i/d->simd*d->id_bytes);
         unsigned lane = i%d->simd;
         ids[lane] = i%d->local[0];
         ids[lane+stride] = i/d->local[0]%d->local[1];
         ids[lane+2*stride] = i/d->local[0]/d->local[1];
      }
   }
   return padded;
}
#endif

unsigned genX(walk)(const struct gpup_dispatch *d) {
   if (!d || !d->mem || (uintptr_t)d->mem % CS_UNIT || d->span<CS_SLOT ||
       d->span%CS_UNIT || !d->payload || d->bytes>CS_MAX_PAYLOAD ||
       (d->simd!=16 && d->simd!=32 && (GFX_VER>=20 || d->simd!=8)) ||
       d->slm>65536 || d->barriers>1 || d->bindings>(GFX_VERx10==120?31u:0u) ||
       (d->grfs!=128 && !(GFX_VER>=30 && (d->grfs==32 || d->grfs==64 || d->grfs==96)))) return 0;
   unsigned items=1;
   for (unsigned i=0;i<3;i++) {
      unsigned n=d->local[i];
      if (!n || n>1024/items || !d->groups[i] || (n&(n-1))) return 0;
      items*=n;
   }
   unsigned threads=(items+d->simd-1)/d->simd;
   if (threads>32) return 0;
   unsigned simd=d->simd==32?2:d->simd==16?1:0;
   unsigned mask=UINT32_MAX>>(32-(items%d->simd?items%d->simd:d->simd));
   unsigned slm=0;
   for (unsigned n=0;n<d->slm;n=n?n*2:1024) slm++;
   uint32_t *start=(void *)d->mem,*dw=start;
   uintptr_t base=(uintptr_t)d->mem;
#if GFX_VERx10 != 125
   unsigned mocs=GFX_VERx10==120 ? 6 : 2;
#endif
   CS_EMIT(PIPELINE_SELECT, p, p.MaskBits=3; p.PipelineSelection=2);
#if GFX_VERx10 == 120
   if (d->id_bytes && d->id_bytes!=(d->simd==32?192u:96u)) return 0;
   unsigned indirect=lp_payload(d,threads);
   // Use a fresh IDD per submission. Offset 0 holds the optional sampler.
   CS_EMIT(PIPE_CONTROL, pc, pc.CommandStreamerStallEnable=1; pc.StateCacheInvalidationEnable=1);
   CS_EMIT(MEDIA_VFE_STATE, v,
           v.NumberofURBEntries=1; v.MaximumNumberofThreads=55;
           v.CURBEAllocationSize=indirect/32);
   CS_EMIT(PIPE_CONTROL, pc, pc.CommandStreamerStallEnable=1; pc.StateCacheInvalidationEnable=1);
#else
   if (GFX_VER<20 && d->id_bytes && d->id_bytes!=(d->simd==32?192u:96u)) return 0;
   if (GFX_VER>=20 && d->id_bytes && d->id_bytes!=64 && d->id_bytes!=128 && d->id_bytes!=192)
      return 0;
   const unsigned inlined=GFX_VER>=35 ? 64 : 32;
   unsigned indirect=d->bytes>inlined ? (d->bytes-inlined+63)&~63u : 64;
   memset(d->mem+PARAM,0,indirect);
   if (d->bytes>inlined) memcpy(d->mem+PARAM,d->payload+inlined,d->bytes-inlined);
#if GFX_VER >= 20
   // IGT xe2lpg_compute_exec_compute. The context data address has no
   // entry in Mesa 26.3.2 genxml. Reserve the complete 64 KiB slot.
   *dw++=0x61050001; *dw++=0xe0004000; *dw++=0;
   *dw++=0x610b0001; *dw++=(uint32_t)(base+BIND); *dw++=(base+BIND)>>32;
#if GFX_VER < 35
   CS_EMIT(CFE_STATE,c,c.MaximumNumberofThreads=896; c.OverDispatchControl=2);
#endif
#else
   *dw++=0x61050000; *dw++=0x80000000;
#endif
#endif
#if GFX_VER >= 35
   // Xe3P ocloc uses full addresses, including the ISA pointer. The
   // cross-thread data starts with indirect and scratch pointers, not
   // global offsets. Spilling kernels are not accepted by the reader.
   CS_EMIT(STATE_BASE_ADDRESS,b,
           b.BaseAddressdisable=true; b.StatelessDataPortAccessMOCS=mocs;
           b.L1CacheControl=L1CC_WB);
   CS_EMIT(COMPUTE_WALKER_2,w,
           w.body.MaximumNumberofThreads=896; w.body.OverDispatchControl=2;
           w.body.MessageSIMD=w.body.SIMDSize=simd; w.body.EmitInlineParameter=true;
           w.body.GenerateLocalID=d->id_bytes!=0;
           w.body.EmitLocal=(1u<<(d->id_bytes/64))-1; w.body.ExecutionMask=mask;
           w.body.LocalXMaximum=d->local[0]-1; w.body.LocalYMaximum=d->local[1]-1;
           w.body.LocalZMaximum=d->local[2]-1;
           w.body.ThreadGroupIDXDimension=d->groups[0]; w.body.ThreadGroupIDYDimension=d->groups[1];
           w.body.ThreadGroupIDZDimension=d->groups[2];
           w.body.InterfaceDescriptor.KernelStartPointer=base+KERNEL;
           w.body.InterfaceDescriptor.RegistersPerThread=d->grfs/32-1;
           w.body.InterfaceDescriptor.NumberofThreadsinGPGPUThreadGroup=threads;
           w.body.InterfaceDescriptor.SharedLocalMemorySize=slm;
           w.body.InterfaceDescriptor.NumberOfBarriers=d->barriers;
           w.body.InterfaceDescriptor.ThreadGroupDispatchSize=threads<=16?0:threads<=32?2:4;
           w.body.Post_sync_opn0.MOCS=w.body.Post_sync_opn1.MOCS=mocs;
           w.body.Post_sync_opn2.MOCS=w.body.Post_sync_opn3.MOCS=mocs;
           w.body.Post_sync_opn0.Operation=3; w.body.Post_sync_opn0.DataportPipelineFlush=true;
           w.body.Post_sync_opn0.DataportSubsliceCacheFlush=true;
           w.body.Post_sync_opn0.DestinationAddress=base+d->span-CS_UNIT;
           memcpy(w.body.InlineData,d->payload,d->bytes<64?d->bytes:64);
           w.body.InlineData[0]=base+PARAM; w.body.InlineData[1]=(base+PARAM)>>32);
#else
#if GFX_VERx10 == 125
   // Keep the previously exercised Xe-LPG state words exactly, including
   // the IGT cache policy fields not modelled in the Gen125 XML.
   uintptr_t surf=base+SURF, dyn=base+DYN;
   const uint32_t state[] = {
      0x72000004,0,0,0x03808800,0,0,
      0x61010014,base|0x21,base>>32,0x28000,surf|0x21,surf>>32,
      dyn|0x21,dyn>>32,0,0,base|0x21,base>>32,d->span+1,CS_UNIT+1,0,d->span+1,
      surf|0x21,surf>>32,0x7fbf,dyn|0x21,dyn>>32,CS_UNIT,
      0x79190002,surf|2,surf>>32,2*CS_UNIT
   };
   memcpy(dw,state,sizeof state);
   dw+=sizeof state/4;
#else
   CS_EMIT(STATE_BASE_ADDRESS,b,
           b.GeneralStateBaseAddressModifyEnable=b.SurfaceStateBaseAddressModifyEnable=true;
           b.DynamicStateBaseAddressModifyEnable=b.InstructionBaseAddressModifyEnable=true;
           b.GeneralStateMOCS=b.SurfaceStateMOCS=b.DynamicStateMOCS=b.InstructionMOCS=mocs;
           b.IndirectObjectMOCS=b.BindlessSurfaceStateMOCS=b.BindlessSamplerStateMOCS=mocs;
           b.StatelessDataPortAccessMOCS=mocs;
           b.GeneralStateBaseAddress=b.InstructionBaseAddress=base;
           b.SurfaceStateBaseAddress=base+SURF; b.DynamicStateBaseAddress=base+DYN;
           b.GeneralStateBufferSizeModifyEnable=b.DynamicStateBufferSizeModifyEnable=true;
           b.InstructionBuffersizeModifyEnable=true;
           b.GeneralStateBufferSize=b.InstructionBufferSize=d->span/4096;
           b.DynamicStateBufferSize=CS_UNIT/4096;
           b.BindlessSurfaceStateBaseAddressModifyEnable=true;
           b.BindlessSurfaceStateBaseAddress=base+SURF;
           b.BindlessSamplerStateBaseAddressModifyEnable=true;
           b.BindlessSamplerStateBaseAddress=base+DYN;
           b.BindlessSamplerStateBufferSize=CS_UNIT/4096;
#if GFX_VERx10 == 120
           b.IndirectObjectBaseAddressModifyEnable=b.IndirectObjectBufferSizeModifyEnable=true;
           b.IndirectObjectBaseAddress=base; b.IndirectObjectBufferSize=d->span/4096;
           b.BindlessSurfaceStateSize=CS_UNIT/4096;
#else
           b.L1CacheControl=L1CC_WB;
           b.BindlessSurfaceStateSize=CS_UNIT/64-1;
#endif
           );
#endif
   struct GENX(INTERFACE_DESCRIPTOR_DATA) id={
      .KernelStartPointer=KERNEL, .SamplerCount=d->sampler,
      .NumberofThreadsinGPGPUThreadGroup=threads,.SharedLocalMemorySize=slm,
   };
#if GFX_VERx10 == 120
   id.BindingTableEntryCount=d->bindings;
   id.DenormMode=1;
   id.ThreadPreemptionDisable=1;
   id.ConstantURBEntryReadLength=d->id_bytes/32;
   id.CrossThreadConstantDataReadLength=(d->bytes+31)/32;
   id.BarrierEnable=d->barriers;
   GENX(INTERFACE_DESCRIPTOR_DATA_pack)(d,d->mem+DYN+64,&id);
   CS_EMIT(PIPE_CONTROL, pc, pc.CommandStreamerStallEnable=1);
   CS_EMIT(MEDIA_STATE_FLUSH, f, (void)f);
   CS_EMIT(MEDIA_INTERFACE_DESCRIPTOR_LOAD,l,
           l.InterfaceDescriptorTotalLength=32; l.InterfaceDescriptorDataStartAddress=64);
   CS_EMIT(GPGPU_WALKER,w,w.IndirectDataLength=indirect; w.IndirectDataStartAddress=PARAM;
           w.ThreadWidthCounterMaximum=threads-1; w.SIMDSize=simd;
           w.ThreadGroupIDXDimension=d->groups[0]; w.ThreadGroupIDYDimension=d->groups[1];
           w.ThreadGroupIDZDimension=d->groups[2]; w.RightExecutionMask=mask;
           w.BottomExecutionMask=UINT32_MAX);
   CS_EMIT(MEDIA_STATE_FLUSH, f, (void)f);
#else
#if GFX_VER >= 20
   CS_EMIT(3DSTATE_BINDING_TABLE_POOL_ALLOC,b,b.MOCS=mocs;
           b.BindingTablePoolBaseAddress=base+SURF; b.BindingTablePoolBufferSize=CS_UNIT/4096);
#endif
   id.ThreadGroupDispatchSize=3;
   id.NumberOfBarriers=d->barriers;
#if GFX_VERx10 == 125
   id.BindingTablePointer=0x10080;
   id.PreferredSLMAllocationSize=d->slm ? 0 : 8;
#elif GFX_VER >= 30
   id.RegistersPerThread=d->grfs/32-1;
#endif
   CS_EMIT(COMPUTE_WALKER,w,
           w.body.IndirectDataLength=indirect; w.body.IndirectDataStartAddress=PARAM;
           w.body.MessageSIMD=w.body.SIMDSize=simd; w.body.EmitInlineParameter=1;
           w.body.GenerateLocalID=d->id_bytes!=0;
           w.body.EmitLocal=!d->id_bytes?0:GFX_VER<20?7:(1u<<(d->id_bytes/64))-1;
           w.body.ExecutionMask=mask; w.body.LocalXMaximum=d->local[0]-1;
           w.body.LocalYMaximum=d->local[1]-1; w.body.LocalZMaximum=d->local[2]-1;
           w.body.ThreadGroupIDXDimension=d->groups[0]; w.body.ThreadGroupIDYDimension=d->groups[1];
           w.body.ThreadGroupIDZDimension=d->groups[2]; w.body.InterfaceDescriptor=id;
           w.body.PostSync.Operation=3; w.body.PostSync.HDCPipelineFlush=true;
#if GFX_VER >= 20
           w.body.PostSync.DataportSubsliceCacheFlush=true;
#endif
           w.body.PostSync.MOCS=GFX_VER>=20?4:8;
           w.body.PostSync.DestinationAddress=base+d->span-CS_UNIT;
           memcpy(w.body.InlineData,d->payload,d->bytes<32?d->bytes:32));
#if GFX_VERx10 == 125
   dw[-13]|=1u<<12; // dataport subslice flush, IGT xelpg
#endif
#endif
#endif
   return dw-start;
}
