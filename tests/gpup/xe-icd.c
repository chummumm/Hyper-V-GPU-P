// SPDX-License-Identifier: MIT
// Load the delivered library, replace only the DRM call boundary in this
// executable. No render node, WDDM device, queue or allocation is needed.
#include <dlfcn.h>
#include <stdarg.h>
#include <va/va_backend.h>
#include <va/va_drmcommon.h>
#include "device.h"
#include "gpup_policy.h"
#include "xe-ioctl.h"

int ioctl(int fd, unsigned long request, ...) {
   if (fd!=27 || (request!=DRM_IOCTL_GPUP_INFO && request!=DRM_IOCTL_GPUP_SUBMIT)) {
      errno=ENOTTY;
      return -1;
   }
   va_list args;
   va_start(args,request);
   int rc=request==DRM_IOCTL_GPUP_INFO ?
      fake_ioctl(fd, request, va_arg(args,struct gpup_info *)) :
      fake_ioctl(fd, request, va_arg(args,struct gpup_request *));
   va_end(args);
   return rc;
}

static void *load(const char *name) {
   void *lib=dlopen(name,RTLD_NOW|RTLD_LOCAL);
   if (!lib) { fprintf(stderr,"%s: %s\n",name,dlerror()); exit(1); }
   return lib;
}
static VAStatus (*initialize)(VADriverContextP);

static bool query(unsigned pci, bool expected) {
   device=pci;
   struct VADriverVTable api={0};
   struct drm_state drm={.fd=27};
   struct VADriverContext c={.vtable=&api,.drm_state=&drm,.display_type=VA_DISPLAY_DRM_RENDERNODES};
   unsigned before=closes;
   VAStatus status=initialize(&c);
   assert((status==VA_STATUS_SUCCESS)==expected);
   assert(closes==before+1 && !nctx && !nsubmit);
   if (!expected) return false;
   assert(c.max_profiles>0 && c.max_profiles<=32 && c.max_entrypoints<=4 && c.str_vendor);
   VAProfile profiles[32];
   int n=0;
   assert(api.vaQueryConfigProfiles(&c,profiles,&n)==VA_STATUS_SUCCESS);
   bool vvc=false;
   for (int i=0; i<n; ++i) if (profiles[i]==VAProfileVVCMain10) {
      VAEntrypoint entries[4];
      int count=0;
      assert(!api.vaQueryConfigEntrypoints(&c,profiles[i],entries,&count));
      assert(count==1 && entries[0]==VAEntrypointVLD);
      vvc=true;
   }
   for (unsigned i=0; i<2; ++i) {
      VAConfigAttrib attr={.type=VAConfigAttribRTFormat,
                           .value=i ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420};
      VAConfigID config=VA_INVALID_ID;
      status=api.vaCreateConfig(&c,VAProfileVVCMain10,VAEntrypointVLD,&attr,1,&config);
      assert((status==VA_STATUS_SUCCESS)==vvc);
      if (!vvc) continue;
      VASurfaceAttrib surface[16];
      unsigned length=16;
      assert(!api.vaQuerySurfaceAttributes(&c,config,surface,&length));
      assert(length==7 && surface[0].value.value.i==VA_FOURCC_NV12 &&
             surface[1].value.value.i==VA_FOURCC_P010);
      assert(!api.vaDestroyConfig(&c,config));
   }
   VAConfigID invalid;
   assert(api.vaCreateConfig(&c,VAProfileVVCMain10,VAEntrypointEncSliceLP,NULL,0,&invalid));
   assert(!api.vaTerminate(&c) && !c.pDriverData);
   return vvc;
}

int main(void) {
   void *va=load("accelp_drv_video.so");
   void *gl=load("libgallium-26.3.2.so");
   void *gbm=load("accelp_gbm.so");
   void *vk=load("accelp.so");
   assert(va==gl && gl==gbm && gbm==vk);
   initialize=dlsym(va,"__vaDriverInit_1_22");
   assert(initialize && dlsym(gbm,"gbmint_get_backend"));
   assert(dlsym(vk,"vk_icdGetInstanceProcAddr") && dlsym(vk,"vk_icdGetPhysicalDeviceProcAddr"));
   int (*negotiate)(uint32_t *)=dlsym(vk,"vk_icdNegotiateLoaderICDInterfaceVersion");
   uint32_t version=7;
   assert(negotiate && !negotiate(&version) && version && version<=7);
   int (*platforms)(unsigned,void **,unsigned *)=dlsym(gl,"clIcdGetPlatformIDsKHR");
   unsigned count=0;
   assert(platforms && !platforms(0,NULL,&count) && count==1);
   init_nodes();
   const unsigned total=sizeof gpup_devices/sizeof *gpup_devices;
   unsigned vvc=0;
   for (unsigned i=0;i<total;++i) {
      const struct gpup_backend *hw=gpup_devices+i;
      bool available=query(hw->device,true);
      assert(available==gpup_vvc_decode(hw));
      vvc+=available;
   }
   assert(vvc==29);
   query(0xffff,false);
   new_kernel=false;
   query(0x64a0,false);
   assert(!query(GPUP_VALIDATED_DEVICE,true));
   new_kernel=true;
   nodes[2].gpu_mmu=nodes[8].gpu_mmu=0;
   assert(!query(0x64a0,true));
   assert(!nctx && !nsubmit);
   assert(!dlclose(va) && !dlclose(gl) && !dlclose(gbm) && !dlclose(vk));
   printf("ICD: VA %u devices, %u VVC, Vulkan loader interface %u, OpenCL and GBM aliases OK\n",
          total,vvc,version);
   return 0;
}
