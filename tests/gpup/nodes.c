// SPDX-License-Identifier: MIT
// Read all reported ordinal slots on the validated 7D67 GPU-P partition.
// The optional signal test uses only KMT fences, no engine-specific batches.
#include "device.h"
static int signal_node(int fd, unsigned node) {
   struct gpu g = {.fd = -1};
   if (init_hw(&g, fd, UNIT, node)) return -1;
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

int main(int argc, char **argv) {
   bool signals = argc == 2 && !strcmp(argv[1], "--signals");
   if (argc != 1 && !signals) return 2;
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   struct d3dkmt_adapterinfo a[16] = {0};
   struct d3dkmt_enumadapters3 list = {.adapter_count = 16, .adapters = (uintptr_t)a};
   if (fd < 0 || GPUP_CALL(fd, ENUMADAPTERS3, &list) < 0 || list.adapter_count != 1)
      return 1;
   uint32_t ids[7] = {0};
   struct d3dkmt_queryadapterinfo q = {.adapter = a[0].adapter_handle, .type = 31,
      .private_data = (uintptr_t)ids, .private_data_size = sizeof ids};
   if (GPUP_CALL(fd, QUERYADAPTERINFO, &q) < 0 || ids[1] != 0x8086 || ids[2] != 0x7d67)
      return 1;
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
      if (signals && matches_node(&m, i)) {
         int test = signal_node(fd, i);
         printf(" signals=%s", test ? "failed" : "8/8");
         if (test) rc = 1;
      }
      puts("");
      fflush(stdout);
   }
   struct d3dkmt_closeadapter close_adapter = {q.adapter};
   if (GPUP_CALL(fd, CLOSEADAPTER, &close_adapter) < 0) rc = 1;
   close(fd);
   return rc;
}
