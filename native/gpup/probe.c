// SPDX-License-Identifier: MIT
// Inventory only. No contexts, allocations, signals or GPU command buffers.
#include "device.h"
#include <ctype.h>

static void describe(uint32_t vendor, uint32_t device, bool dec, bool enc) {
   const struct gpup_backend *hw = gpup_lookup(vendor, device);
   printf("\"pci\":\"%04x:%04x\",\"known\":%s", vendor, device, hw ? "true" : "false");
   if (!hw) return;
   const struct gpup_family *f = hw->family;
   static const char *const media[] = { "none", "Xe-M", "Xe-LPM+", "Xe2-LPM", "Xe3-LPM", "Xe3P-LPM" };
   printf(",\"platform\":\"%s\",\"graphics\":\"%s\",\"gfx_verx10\":%u,"
          "\"media\":\"%s\",\"layout\":\"%s\",\"ocloc_target\":\"%s\","
          "\"codecs\":{\"vvc_decode\":%s,\"vvc_encode\":false,\"av1_encode\":%s,\"vp9_encode\":%s},"
          "\"validation\":\"%s\"",
          f->platform_name, f->graphics, f->verx10, media[f->video],
          f->verx10 == 120 ? "Y" : "Tile4", hw->compiler_device,
          dec && gpup_vvc_decode(hw) ? "true" : "false",
          enc && f->video != GPUP_VIDEO_XELP ? "true" : "false",
          enc && f->video != GPUP_VIDEO_XE2 ? "true" : "false",
          hw->device == GPUP_VALIDATED_DEVICE ? "reference" : "offline-tested");
}

static int query(int fd, struct d3dkmthandle adapter, unsigned type, void *out, unsigned size) {
   struct d3dkmt_queryadapterinfo q = {
      .adapter=adapter, .type=type, .private_data=(uintptr_t)out, .private_data_size=size
   };
   return GPUP_CALL(fd, QUERYADAPTERINFO, &q);
}

static int report(int fd) {
   struct gpup_identity id;
   if (gpup_identify(fd, &id)) { perror("accelp-probe: identify one GPU-P adapter"); return 1; }
   struct gpup_metadata nodes[GPUP_NODE_LIMIT];
   struct gpup_routes map;
   struct gpup_health health = {0};
   const struct gpup_backend *hw = gpup_lookup(id.vendor, id.device);
   uint64_t kmd = 0;
   uint32_t wddm = 0;
   int k = query(fd, id.adapter, 49, &kmd, sizeof kmd);
   int w = query(fd, id.adapter, 13, &wddm, sizeof wddm);
   int h = ioctl(fd, DRM_IOCTL_GPUP_HEALTH, &health);
   int rc = gpup_read_nodes(fd, id.adapter, nodes);
   if (close_adapter(fd, id.adapter) < 0 || rc) {
      perror("accelp-probe: metadata");
      return 1;
   }
   gpup_resolve(hw, nodes, &map);
   printf("{\"schema\":1,\"mode\":\"report\",");
   bool compatible = gpup_kernel_matches(hw, id.flags);
   describe(id.vendor, id.device, compatible && gpup_route_at(&map, GPUP_DECODE, 0),
            compatible && gpup_route_at(&map, GPUP_ENCODE, 0));
   printf(",\"compatible_kernel\":%s,\"kmd\":",
          compatible ? "true" : "false");
   if (k < 0 || !kmd) printf("null");
   else printf("\"%u.%u.%u.%u\"", (unsigned)(kmd>>48), (unsigned)(kmd>>32)&65535,
               (unsigned)(kmd>>16)&65535, (unsigned)kmd&65535);
   printf(",\"wddm\":");
   if (w < 0 || !wddm) printf("null"); else printf("%u", wddm);
   printf(",\"client_limit_bytes\":");
   if (h < 0 || health.abi != GPUP_ABI) printf("null");
   else printf("%llu", (unsigned long long)health.limit_bytes);
   printf(",\"nodes\":[");
   bool first = true;
   for (unsigned i=0; i<GPUP_NODE_LIMIT; i++) {
      const struct gpup_metadata *n = &nodes[i];
      if (n->ordinal != i || (!n->engine && !n->gpu_mmu && !n->io_mmu && !n->name[0])) continue;
      printf("%s{\"ordinal\":%u,\"type\":%u,\"gpu_mmu\":%u,\"io_mmu\":%u,\"flags\":%u}",
             first ? "" : ",",i,n->engine,n->gpu_mmu,n->io_mmu,n->flags);
      first=false;
   }
   printf("],\"candidate_routes\":[");
   static const char *const names[] = {"render","copy","decode","encode","process","compute"};
   for (unsigned i=0; i<map.count; i++)
      printf("%s{\"use\":\"%s\",\"ordinal\":%u}", i ? "," : "",
             names[map.routes[i].purpose],map.routes[i].ordinal);
   puts("]}");
   return 0;
}

static int pci_id(const char *s, unsigned *v, unsigned *d) {
   if (strlen(s) != 9 || s[4] != ':') return 0;
   for (unsigned i=0; i<9; i++)
      if (i != 4 && !isxdigit((unsigned char)s[i])) return 0;
   *v = strtoul(s,NULL,16);
   *d = strtoul(s+5,NULL,16);
   return 1;
}

int main(int argc, char **argv) {
   unsigned v,d;
   if (argc == 3 && !strcmp(argv[1],"--pci") && pci_id(argv[2],&v,&d)) {
      printf("{\"schema\":1,\"mode\":\"catalog\",");
      describe(v,d,true,true);
      puts("}");
      return gpup_lookup(v,d) ? 0 : 3;
   }
   if (argc == 2 && !strcmp(argv[1],"--list")) {
      puts("[");
      for (unsigned i=0; i<sizeof gpup_devices/sizeof *gpup_devices; ++i) {
         printf("%s{",i ? ",\n" : "");
         describe(gpup_devices[i].vendor,gpup_devices[i].device,true,true);
         printf("}");
      }
      puts("\n]");
      return 0;
   }
   if ((argc == 2 || argc == 3) && !strcmp(argv[1],"--report")) {
      int fd=open(argc == 3 ? argv[2] : "/dev/dri/renderD128",O_RDONLY|O_CLOEXEC);
      if (fd < 0) { perror("accelp-probe: open"); return 1; }
      int rc=report(fd);
      close(fd);
      return rc;
   }
   fputs("usage: accelp-probe --report [render-node] | --pci 8086:46d1 | --list\n",stderr);
   return 2;
}
