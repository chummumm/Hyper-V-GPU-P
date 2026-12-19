// SPDX-License-Identifier: MIT
// Link against the patched Mesa device-info library. Never open a DRM node.
#include "device.h"
#include "intel/dev/intel_device_info.h"

bool intel_gpup_device_info(struct intel_device_info *, const struct gpup_intel_info *);

int main(void) {
   assert(!unsetenv("INTEL_FORCE_PROBE"));
   unsigned count=0, nvlp=0;
   for (unsigned i=0; i<sizeof gpup_devices/sizeof *gpup_devices; i++) {
      const struct gpup_backend *hw=gpup_devices+i;
      struct intel_device_info d={0};
      if (!intel_gpup_device_info(&d,hw->intel)) {
         fprintf(stderr,"no Mesa profile for %04x (expected GFX %u)\n", hw->device,hw->family->verx10);
         return 1;
      }
      assert(d.verx10==hw->family->verx10 && d.pci_device_id==hw->device);
      assert(d.num_slices && d.subslice_total && intel_device_info_eu_total(&d));
      assert(d.slice_masks && d.max_subslices_per_slice && d.subslice_slice_stride);
      unsigned first=__builtin_ctz(d.slice_masks)*d.subslice_slice_stride;
      bool populated=false;
      for (unsigned j=0;j<d.subslice_slice_stride;++j) populated|=d.subslice_masks[first+j]!=0;
      assert(populated && intel_device_info_get_eu_count_first_subslice(&d)>0);
      if (hw->intel->eu_count)
         assert(intel_device_info_eu_total(&d)==hw->intel->eu_count);
      assert(!d.has_local_mem && !d.has_flat_ccs && !d.has_aux_map && d.urb.size);
      assert(d.mem_alignment==65536 && d.gtt_size==hw->intel->gtt_size);
      assert(!d.probe_forced && d.engine_class_supported_count[INTEL_ENGINE_CLASS_RENDER]==1);
      if (hw->family->platform==GPUP_NVLP) nvlp++;
      count++;
   }
   struct intel_device_info d={0};
   struct gpup_intel_info wrong=*gpup_lookup(0x8086,0xd750)->intel;
   assert(!setenv("INTEL_FORCE_PROBE","!d750",1));
   assert(!intel_gpup_device_info(&d,&wrong));
   assert(!unsetenv("INTEL_FORCE_PROBE"));
   wrong=*gpup_lookup(0x8086,0x64a0)->intel;
   wrong.verx10=120;
   assert(!intel_gpup_device_info(&d,&wrong));
   assert(nvlp==9 && count>=106);
   printf("Mesa: %u PCI profiles (%u NVL-P), explicit exclusion and wrong GFX rejected\n",count,nvlp);
}
