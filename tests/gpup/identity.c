// SPDX-License-Identifier: MIT
// Standard read-only adapter queries. Never creates a device or queue.
#include "device.h"
int main(int argc, char **argv)
{
   int fd = open(argc > 1 ? argv[1] : "/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   struct gpup_info info = {0};
   struct d3dkmthandle adapter = {0};
   if (fd < 0 || ioctl(fd, DRM_IOCTL_GPUP_INFO, &info) || info.abi != GPUP_ABI)
      return 1;
   const struct gpup_backend *h = open_backend(fd, &adapter);
   if (!h) return 2;
   uint64_t kmd = 0;
   uint32_t wddm = 0;
   struct d3dkmt_queryadapterinfo q = {.adapter=adapter, .type=49,
      .private_data=(uintptr_t)&kmd, .private_data_size=sizeof kmd};
   int version = GPUP_CALL(fd, QUERYADAPTERINFO, &q);
   int kerr = version < 0 ? errno : 0;
   q.type=13;
   q.private_data=(uintptr_t)&wddm;
   q.private_data_size=sizeof wddm;
   int api = GPUP_CALL(fd, QUERYADAPTERINFO, &q);
   printf("abi=%u ops=%llx pci=%04x:%04x kmd=%llu.%llu.%llu.%llu version_errno=%d wddm=%u wddm_errno=%d\n",
          info.abi, (unsigned long long)info.operations,h->vendor,h->device,
          (unsigned long long)(kmd>>48), (unsigned long long)((kmd>>32)&0xffff),
          (unsigned long long)((kmd>>16)&0xffff), (unsigned long long)(kmd&0xffff), kerr,wddm,api<0?errno:0);
   struct d3dkmt_closeadapter c = {adapter};
   if (GPUP_CALL(fd, CLOSEADAPTER, &c)) return 3;
   close(fd);
   return !kerr && kmd && !api && wddm ? 0 : 77;
}
