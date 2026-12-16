// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stddef.h>
#include <linux/types.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define __packed __attribute__((packed))
#include "d3dkmthk.h"
#include "transport.h"

// D3DKMT_QUERY_DEVICE_IDS contains the physical index followed by
// D3DKMT_DEVICE_IDS. The subsystem vendor and device occupy separate UINTs.
struct gpup_device_ids {
   uint32_t index, vendor, device, subvendor, subsystem, revision, bus;
};
_Static_assert(sizeof(struct gpup_device_ids)==28, "QUERY_DEVICE_IDS layout");

int gpup_physical_ids(int fd, uint32_t id[5]) {
   struct gpup_info info = {0};
   if (ioctl(fd, DRM_IOCTL_GPUP_INFO, &info) || info.abi != GPUP_ABI)
      return 0;
   struct d3dkmt_adapterinfo a[16] = {0};
   struct d3dkmt_enumadapters3 list = {.adapter_count = 16, .adapters = (uintptr_t)a};
   if (GPUP_CALL(fd, ENUMADAPTERS3, &list) < 0) return 0;
   struct gpup_device_ids v = {0};
   int ok = 0;
   if (list.adapter_count == 1) {
      struct d3dkmt_queryadapterinfo q = {.adapter = a[0].adapter_handle,
         .type = 31, .private_data = (uintptr_t)&v, .private_data_size = sizeof v};
      if (GPUP_CALL(fd, QUERYADAPTERINFO, &q) >= 0 &&
          v.vendor && v.vendor < 65535 && v.device && v.device < 65535) {
         id[0]=v.vendor; id[1]=v.device; id[2]=v.subvendor;
         id[3]=v.subsystem; id[4]=v.revision;
         ok = 1;
      }
   }
   for (unsigned i=0; i<list.adapter_count && i<16; i++) {
      struct d3dkmt_closeadapter close = {a[i].adapter_handle};
      if (GPUP_CALL(fd, CLOSEADAPTER, &close) < 0) ok=0;
   }
   return ok;
}
