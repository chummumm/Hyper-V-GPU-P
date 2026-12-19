// SPDX-License-Identifier: MIT
// Read all reported ordinal slots on the validated 7D67 GPU-P partition.
// The optional signal test uses only KMT fences, no engine-specific batches.
#include "device.h"
static int signal_node(int fd, const struct gpup_route *route) {
   struct gpu g = {.fd = -1};
   if (init_hw(&g, fd, UNIT, route->purpose)) return -1;
   if (g.node != route->ordinal) {
      shutdown_hw(&g);
      return -1;
   }
   int rc = 0;
   for (__u64 target = 1; target <= 8; target++) {
      struct d3dkmt_signalsynchronizationobjectfromgpu s = {
         .context = g.context, .object_count = 1, .objects = (uintptr_t)&g.fence.sync_object,
         .monitored_fence_values = (uintptr_t)&target};
      if (GPUP_CALL(g.fd, SIGNALSYNCHRONIZATIONOBJECTFROMGPU, &s) < 0 ||
          !wait_for(g.fence.info.monitored_fence.fence_cpu_virtual_address, target)) {
         rc = -1;
         break;
      }
   }
   return shutdown_hw(&g) | rc;
}

// Plain WDDM context plus a single monitored-fence signal. Never build
// engine-specific state, map a batch, or submit one to an unnamed slot.
// The production driver keeps its stricter allow-list.
static int check_slot(int fd, struct d3dkmthandle adapter, unsigned i) {
   struct d3dkmt_createdevice dev = {.adapter = adapter};
   if (GPUP_CALL(fd, CREATEDEVICE, &dev) < 0) return 1;
   struct arl_context data;
   uint32_t hwid = 0;
   arl_pack_context(&data, i == 5 ? GPUP_COMPUTE : GPUP_RENDER, getpid(), &hwid);
   struct d3dkmt_createcontextvirtual ctx = {
      .device = dev.device, .node_ordinal = i, .priv_drv_data = (uintptr_t)&data,
      .priv_drv_data_size = sizeof data};
   struct d3dkmt_createsynchronizationobject2 f = {
      .device = dev.device, .info.type = _D3DDDI_MONITORED_FENCE};
   int rc = 0;
   if (GPUP_CALL(fd, CREATECONTEXTVIRTUAL, &ctx) < 0) {
      printf(" context=denied errno=%d", errno);
      rc = i < 7;
   } else {
      printf(" context=created");
      if (GPUP_CALL(fd, CREATESYNCHRONIZATIONOBJECT, &f) < 0) {
         printf(" fence=failed errno=%d", errno);
         rc = 1;
      } else {
         __u64 value = 1;
         struct d3dkmt_signalsynchronizationobjectfromgpu sig = {
            .context = ctx.context, .object_count = 1, .objects = (uintptr_t)&f.sync_object,
            .monitored_fence_values = (uintptr_t)&value};
         volatile __u64 *addr = f.info.monitored_fence.fence_cpu_virtual_address;
         if (!addr || *addr) {
            printf(" fence=invalid");
            rc = 1;
         } else if (GPUP_CALL(fd, SIGNALSYNCHRONIZATIONOBJECTFROMGPU, &sig) < 0) {
            printf(" signal=denied errno=%d", errno);
            rc = i < 7;
         } else if (!wait_for(addr, value) || *addr != value) {
            printf(" signal=incomplete");
            rc = 1;
         } else {
            printf(" signal=completed");
         }
      }
      struct d3dkmt_destroycontext dc = {ctx.context};
      if (GPUP_CALL(fd, DESTROYCONTEXT, &dc) < 0) rc = 1;
      if (f.sync_object.v) {
         struct d3dkmt_destroysynchronizationobject df = {f.sync_object};
         if (GPUP_CALL(fd, DESTROYSYNCHRONIZATIONOBJECT, &df) < 0) rc = 1;
      }
   }
   struct d3dkmt_destroydevice dd = {dev.device};
   if (GPUP_CALL(fd, DESTROYDEVICE, &dd) < 0) rc = 1;
   return rc;
}

int main(int argc, char **argv) {
   bool signals = argc == 2 && !strcmp(argv[1], "--signals");
   bool slots = argc == 2 && !strcmp(argv[1], "--check-slots");
   if (argc != 1 && !signals && !slots) return 2;
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   struct d3dkmt_adapterinfo a[16] = {0};
   struct d3dkmt_enumadapters3 list = {.adapter_count = 16, .adapters = (uintptr_t)a};
   if (fd < 0 || GPUP_CALL(fd, ENUMADAPTERS3, &list) < 0 || list.adapter_count != 1)
      return 1;
   uint32_t ids[7] = {0};
   struct d3dkmt_queryadapterinfo q = {.adapter = a[0].adapter_handle, .type = 31,
      .private_data = (uintptr_t)ids, .private_data_size = sizeof ids};
   if (GPUP_CALL(fd, QUERYADAPTERINFO, &q) < 0) return 1;
   const struct gpup_backend *hw = gpup_lookup(ids[1], ids[2]);
   if (!hw || (slots && hw->device != GPUP_VALIDATED_DEVICE)) return 1;
   struct gpu probe = {.fd=fd, .hw=hw, .adapter=q.adapter};
   if (discover_routes(&probe)) return 1;
   int rc = 0;
   for (unsigned i = 0; i < 15; i++) {
      struct gpup_metadata m;
      if (read_node(fd, q.adapter, i, &m) < 0 || m.ordinal != i) {
         fprintf(stderr, "metadata unavailable: node %u\n", i);
         rc = 1;
         continue;
      }
      printf("node=%u type=%u name=", i, m.engine);
      for (unsigned j = 0; j < 32 && m.name[j]; j++)
         putchar(m.name[j] >= 32 && m.name[j] < 127 ? m.name[j] : '?');
      printf(" gpu_mmu=%u io_mmu=%u flags=%x", m.gpu_mmu, m.io_mmu, m.flags);
      for (unsigned j=0; signals && j<probe.routes.count; j++) {
         const struct gpup_route *r = &probe.routes.routes[j];
         if (r != gpup_route_at(&probe.routes, r->purpose, 0) || !gpup_matches(r, &m)) continue;
         int test = signal_node(fd, r);
         printf(" signals=%s", test ? "failed" : "8/8");
         if (test) rc = 1;
      }
      if (slots && (i == 0 || i == 5 || (i >= 7 && !m.engine && !m.name[0] &&
                                               !m.flags && !m.gpu_mmu && !m.io_mmu)))
         rc |= check_slot(fd, q.adapter, i);
      puts("");
      fflush(stdout);
   }
   struct d3dkmt_closeadapter close_adapter = {q.adapter};
   if (GPUP_CALL(fd, CLOSEADAPTER, &close_adapter) < 0) rc = 1;
   close(fd);
   return rc;
}
