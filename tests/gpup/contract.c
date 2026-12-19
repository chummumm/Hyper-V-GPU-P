// SPDX-License-Identifier: GPL-2.0-only
// Exercise client retirement on our own descriptor. No reset is sent to the host.
#include <linux/sync_file.h>
#include <poll.h>
#include "device.h"
#include "gpup_policy.h"

_Static_assert(sizeof(struct gpup_health) == 64 && sizeof(struct gpup_info) == 16 &&
               sizeof(struct gpup_bind) == 24 && sizeof(struct gpup_request) == 24 &&
               sizeof(struct gpup_new_client) == 8, "UAPI drift");

static void check_records(void)
{
   struct gpup_node_info node = {.ordinal=1, .engine=2, .gpu_mmu=1};
   struct arl_context ctx;
   struct arl_header h;
   uint32_t hwid = 0;
   assert(sizeof(node) == 78 && gpup_profile_for(0x8086, 0x7d67) == 1);
   assert(!gpup_profile_for(0x8086, 0xffff) && !gpup_engine(1, 4, &node));
   assert(gpup_engine(1, 1, &node) == 1);
   node.gpu_mmu = 0;
   assert(!gpup_engine(1, 1, &node));
   arl_pack_context(&ctx, GPUP_DECODE, getpid(), &hwid);
   assert(gpup_context_ok(&ctx, sizeof ctx, 1, getpid()));
   ctx.bytes[143] = 1;
   assert(!gpup_context_ok(&ctx, sizeof ctx, 1, getpid()));
   arl_pack_header(&h, GPUP_DECODE, 1ULL << 48, 42);
   assert(!gpup_header_ok(&h, sizeof h, 1, 4096, 8));
   arl_pack_header(&h, GPUP_DECODE, (1ULL << 47) + 4096, 42);
   assert(gpup_header_ok(&h, sizeof h, 1, 4096, 8));
   assert(!gpup_header_ok(&h, sizeof h, 4, 4096, 8));
   h.bytes[183] = 1;
   assert(!gpup_header_ok(&h, sizeof h, 1, 4096, 8));
   puts("contract: offline ABI and records OK");
}

static struct gpup_health health(int fd)
{
   struct gpup_health h = {0};
   assert(!ioctl(fd, DRM_IOCTL_GPUP_HEALTH, &h) && h.abi == GPUP_ABI);
   return h;
}

int main(int argc, char **argv)
{
   check_records();
   if (argc == 2 && !strcmp(argv[1], "--offline")) return 0;
   const char *path = "/dev/dri/renderD128";
   int a = open(path, O_RDWR|O_CLOEXEC), b = open(path, O_RDWR|O_CLOEXEC);
   struct gpu g = {.fd=-1}, peer = {.fd=-1};
   if (argc == 2 && !strcmp(argv[1], "--quota")) {
      assert(health(a).limit_bytes == (1ULL << 20));
      assert(!init_hw(&g, a, 4*UNIT, GPUP_RENDER));
      size_t bytes = 1 << 20;
      void *mem = aligned_alloc(UNIT, bytes);
      struct d3dkmt_createstandardallocation heap = {
         .type=_D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP, .existing_heap_data.size=bytes};
      struct d3dddi_allocationinfo2 ai = {.sysmem=(uintptr_t)mem};
      struct d3dkmt_createallocation ca = {.device=g.dev, .standard_allocation=(uintptr_t)&heap,
         .alloc_count=1, .allocation_info=(uintptr_t)&ai,
         .flags={.standard_allocation=1, .existing_sysmem=1}};
      assert(mem && GPUP_CALL(a, CREATEALLOCATION, &ca) < 0 && errno == ENOMEM);
      free(mem);
      assert(!health(a).error && health(a).bound_bytes == 4*UNIT);
      assert(!init_hw(&peer, b, 4*UNIT, GPUP_RENDER));
      assert(!shutdown_hw(&peer) && !shutdown_hw(&g));
      assert(!health(a).bound_bytes && !health(b).bound_bytes);
      close(a);
      close(b);
      puts("quota: ENOMEM without client loss, client accounting independent");
      return 0;
   }
   assert(a >= 0 && b >= 0);
   struct gpup_info info = {0};
   assert(!ioctl(a, DRM_IOCTL_GPUP_INFO, &info));
   assert(info.flags & GPUP_CAP_NEW_CLIENT);
   struct gpup_new_client req_peer = {.abi = GPUP_ABI + 1};
   assert(ioctl(a, DRM_IOCTL_GPUP_NEW_CLIENT, &req_peer) < 0 && errno == EOPNOTSUPP);
   req_peer.abi = GPUP_ABI;
   req_peer.flags = 1;
   assert(ioctl(a, DRM_IOCTL_GPUP_NEW_CLIENT, &req_peer) < 0 && errno == EINVAL);
   req_peer.flags = 0;
   int client = ioctl(a, DRM_IOCTL_GPUP_NEW_CLIENT, &req_peer);
   assert(client >= 0 && fcntl(client, F_GETFD) == FD_CLOEXEC);
   assert(health(client).generation == health(a).generation);
   assert(!init_hw(&g, a, 4*UNIT, GPUP_RENDER));
   struct gpup_health h = health(a);
   assert(h.profile && h.bound_bytes == 4*UNIT && !h.error && !health(b).bound_bytes);
   assert(health(g.fd).generation == h.generation);
   assert(!health(client).bound_bytes && !health(client).error);
   struct d3dkmt_createsyncfile req = {.device=g.dev, .monitored_fence=g.fence.sync_object,
                                      .fence_value=1};
   assert(!GPUP_CALL(a, CREATESYNCFILE, &req));
   struct pollfd pfd = {.fd=req.sync_file_handle, .events=POLLIN};
   assert(poll(&pfd, 1, 0) == 0);
   assert(!ioctl(a, DRM_IOCTL_GPUP_RETIRE));
   assert(poll(&pfd, 1, 500) == 1);
   struct sync_file_info si = {0};
   assert(!ioctl(pfd.fd, SYNC_IOC_FILE_INFO, &si) && si.status == -ETIMEDOUT);
   close(pfd.fd);
   assert(health(g.fd).error == -ETIMEDOUT && !health(b).error);
   assert(ioctl(a, DRM_IOCTL_GPUP_NEW_CLIENT, &req_peer) < 0 && errno == ETIMEDOUT);
   assert(!health(client).error);
   struct d3dkmt_enumadapters3 list = {0};
   assert(GPUP_CALL(a, ENUMADAPTERS3, &list) < 0 && errno == ETIMEDOUT);
   shutdown_hw(&g);
   close(a);
   assert(!init_hw(&peer, client, 4*UNIT, GPUP_RENDER));
   assert(!shutdown_hw(&peer) && !health(client).bound_bytes);
   close(client);
   assert(!init_hw(&peer, b, 4*UNIT, GPUP_RENDER));
   assert(!shutdown_hw(&peer) && !health(b).bound_bytes);
   close(b);
   printf("contract: generation=%llu WDDM=%u retired fence=%d independent reopen OK\n",
          (unsigned long long)h.generation, h.wddm_version, si.status);
   return 0;
}
