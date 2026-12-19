// SPDX-License-Identifier: MIT
// Exercise the three WDDM timelines without submitting any codec commands.
#include "device.h"
#include <poll.h>
#include <linux/sync_file.h>

static int signal_next(struct gpu *g, uint64_t value) {
   struct d3dkmt_signalsynchronizationobjectfromgpu sig = {
      .context = g->context, .object_count = 1,
      .objects = (uintptr_t)&g->fence.sync_object,
      .monitored_fence_values = (uintptr_t)&value,
   };
   if (GPUP_CALL(g->fd, SIGNALSYNCHRONIZATIONOBJECTFROMGPU, &sig)) return -1;
   g->pending = true;
   return 0;
}

int main(void) {
   struct device_group group = {0};
   struct gpu queues[3] = {0};
   const enum gpup_engine stages[] = {GPUP_DECODE, GPUP_RENDER, GPUP_ENCODE};
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   if (fd < 0) return 1;
   int rc = 1;
   unsigned n = 0;
   for (; n < 3; n++)
      if (init_queue(&queues[n], fd, UNIT, stages[n], &group)) goto out;
   if (!queues[0].can_wait_gpu) {
      puts("GPU wait not advertised");
      rc = 77;
      goto out;
   }
   for (uint64_t v = 1; v <= 64; v++) {
      struct d3dkmt_createsyncfile req = {
         .device = queues[2].dev, .monitored_fence = queues[2].fence.sync_object, .fence_value = v
      };
      if (GPUP_CALL(fd, CREATESYNCFILE, &req)) goto out;
      struct pollfd pfd = {.fd=req.sync_file_handle, .events=POLLIN};
      if (poll(&pfd,1,0) != 0) goto out;
      // Half the descriptors are dropped before the producer completes.
      if (v & 1) { close(pfd.fd); pfd.fd = -1; }
      for (unsigned i = 0; i < n; i++) {
         if (i && queue_wait(&queues[i], &queues[i-1], v)) {
            perror("GPU wait");
            goto out;
         }
         if (i && queue_wait(&queues[i], &queues[i-1], v)) goto out;
         if (signal_next(&queues[i], v)) goto out;
      }
      if (!wait_for(queues[n-1].fence.info.monitored_fence.fence_cpu_virtual_address,v))
         goto out;
      if (pfd.fd >= 0) {
         struct sync_file_info info = {0};
         if (poll(&pfd,1,1000) != 1 || ioctl(pfd.fd,SYNC_IOC_FILE_INFO,&info) || info.status != 1)
            goto out;
         close(pfd.fd);
      }
      for (unsigned i = 0; i < n; i++) {
         if (i && queues[i].waits_reused != v) goto out;
         if (*queues[i].fence.info.monitored_fence.fence_cpu_virtual_address != v) goto out;
         queues[i].pending = false;
         queues[i].done = v;
      }
   }
   printf("64 chains, 128 waits, 128 reused, 64 sync files, nodes %u -> %u -> %u\n",
          queues[0].node,queues[1].node,queues[2].node);
   rc = 0;
out:
   while (n) if (shutdown_hw(&queues[--n])) rc = 1;
   close(fd);
   return rc;
}
