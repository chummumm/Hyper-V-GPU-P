// SPDX-License-Identifier: MIT
// No real DRM fd. Exercise the actual probe, UMD and kernel admission rules.
#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>
static int fake_ioctl(int, unsigned long, ...);
#define ioctl fake_ioctl
#define main probe_main
#include "../../native/gpup/probe.c"
#undef main
#undef ioctl
#include "gpup_policy.h"

#include "xe-ioctl.h"

static void catalog(void) {
   unsigned counts[5]={0}, jit=0;
   for (unsigned i=0;i<sizeof gpup_devices/sizeof *gpup_devices;i++) {
      const struct gpup_backend *hw=&gpup_devices[i];
      unsigned id=hw->device, p=hw->family->platform;
      assert(gpup_lookup(0x8086,id)==hw && gpup_profile_for(0x8086,id)==p);
      assert(hw->intel->device_id==id && hw->family->verx10==hw->intel->verx10);
      assert(hw->family->binary<GPUP_BIN_COUNT && hw->family->video);
      assert(!gpup_lookup(0x10de,id) && !gpup_profile_for(0x10de,id));
      assert(!gpup_profile_for(0x8086,0x10000+id));
      counts[hw->family->video-1]++;
      jit+=!!hw->compiler_device;
   }
   assert(!gpup_profile_for(0x8086,0xffff));
   assert(counts[0]==65 && counts[1]==10 && counts[2]==3 && counts[3]==14 && counts[4]==14 && jit==106);
   assert(gpup_lookup(0x8086,0x46d1)->intel->eu_count==24);
}

static void route_test(unsigned pci, bool ccs) {
   device=pci;
   missing_compute=!ccs;
   struct gpu g={.fd=27};
   g.hw=open_backend(27,&g.adapter);
   assert(g.hw && !discover_routes(&g));
   g.fence.info.monitored_fence.fence_gpu_virtual_address=0x100000;
   bool compute=ccs && g.hw->intel->verx10>=125;
   const unsigned order[]={11,6,8,12,7,compute?9:11};
   for (unsigned i=0;i<GPUP_ENGINE_COUNT;i++) {
      assert(!create_queue(&g,i,&g.context,&g.node) && g.node==order[i]);
      unsigned before=lookups;
      assert(!submit_batch(&g,g.context,g.role,0x20000,64,17));
      assert(lookups==before);
   }
   assert(gpup_route_at(&g.routes,GPUP_DECODE,1)->ordinal==2);
   assert(!gpup_route_at(&g.routes,GPUP_DECODE,2));
   assert(!kind(0) && !kind(3) && !kind(4) && !kind(10));
   assert(!close_adapter(g.fd,g.adapter));
}

int main(void) {
   catalog();
   init_nodes();
   assert(!report(27) && closes==1 && !nctx && !nsubmit);
   assert(open_backend(27,NULL) && closes==2);
   new_kernel=false;
   assert(!open_backend(27,NULL) && closes==3);
   device=GPUP_VALIDATED_DEVICE;
   assert(open_backend(27,NULL) && closes==4);
   new_kernel=true;
   device=0xffff;
   assert(!open_backend(27,NULL) && closes==5);
   for (unsigned i=0; i<sizeof gpup_devices/sizeof *gpup_devices; i++) {
      unsigned pci=gpup_devices[i].device;
      route_test(pci,true);
      route_test(pci,false);
   }
   assert(nctx==106*12 && nsubmit==nctx);
   nodes[12].gpu_mmu=0;
   nodes[8].gpu_mmu=0;
   struct gpup_routes r;
   assert(gpup_resolve(gpup_lookup(0x8086,0x46d1),nodes,&r));
   assert(gpup_route_at(&r,GPUP_ENCODE,0)->ordinal==2);
   assert(gpup_route_at(&r,GPUP_DECODE,0)->ordinal==2);
   nodes[2].gpu_mmu=0;
   assert(gpup_resolve(gpup_lookup(0x8086,0x46d1),nodes,&r));
   assert(!gpup_route_at(&r,GPUP_DECODE,0) && !gpup_route_at(&r,GPUP_ENCODE,0));
   fprintf(stderr,"xe: 106 PCI IDs, %u contexts and submissions mocked, zero per-submit discovery\n",nctx);
   return 0;
}
