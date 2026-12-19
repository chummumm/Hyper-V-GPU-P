// SPDX-License-Identifier: MIT
// CPU-only backend contract checks. All KMT operations are mocked here.
#include <assert.h>
#include <sys/ioctl.h>
#include <stdarg.h>
static int mock_ioctl(int, unsigned long, ...);
#define ioctl mock_ioctl
#include "device.h"
#undef ioctl

// Original 7D67 snapshot, retained as a regression fixture.
static const struct gpup_routes arl_routes = { 7, {
   {GPUP_RENDER,  0, 1, NULL},
   {GPUP_COPY,    2, 6, NULL},
   {GPUP_DECODE,  4, 2, NULL},
   {GPUP_DECODE,  1, 2, NULL},
   {GPUP_ENCODE,  1, 2, NULL},
   {GPUP_PROCESS, 3, 4, NULL},
   {GPUP_COMPUTE, 5, 0, gpup_compute_name},
} };

static unsigned vendor, device_id, adapters, closed, created, meta;
static bool reject_preferred, invalid_type;
static int mock_ioctl(int fd, unsigned long op, ...) {
   assert(op == DRM_IOCTL_GPUP_INFO || op == DRM_IOCTL_GPUP_SUBMIT);
   va_list args;
   va_start(args, op);
   void *arg;
   if (op == DRM_IOCTL_GPUP_INFO) arg = va_arg(args, struct gpup_info *);
   else arg = va_arg(args, struct gpup_request *);
   va_end(args);
   if (op == DRM_IOCTL_GPUP_INFO) {
      *(struct gpup_info *)arg = (struct gpup_info){.abi=GPUP_ABI, .flags=GPUP_CAP_REQUIRED};
      return 0;
   }
   struct gpup_request *r = arg;
   assert(fd == 33 && op == DRM_IOCTL_GPUP_SUBMIT && r->abi == GPUP_ABI);
   void *p = (void *)(uintptr_t)r->payload;
   switch (r->operation) {
   case GPUP_OP_ENUMADAPTERS3: {
      struct d3dkmt_enumadapters3 *q = p;
      assert(q->adapter_count >= adapters);
      q->adapter_count = adapters;
      struct d3dkmt_adapterinfo *a = (void *)(uintptr_t)q->adapters;
      for (unsigned i=0; i<adapters; i++) a[i].adapter_handle.v = i+1;
      return 0;
   }
   case GPUP_OP_CLOSEADAPTER:
      assert(((struct d3dkmt_closeadapter *)p)->adapter_handle.v);
      closed++;
      return 0;
   case GPUP_OP_QUERYADAPTERINFO: {
      struct d3dkmt_queryadapterinfo *q = p;
      if (q->type == 31) {
         uint32_t *ids = (void *)(uintptr_t)q->private_data;
         ids[1] = vendor;
         ids[2] = device_id;
         return 0;
      }
      assert(q->type == 25);
      struct gpup_metadata *m = (void *)(uintptr_t)q->private_data;
      assert(m->ordinal == 4 || m->ordinal == 1);
      meta++;
      m->engine = invalid_type ? 0 : 2;
      m->gpu_mmu = 1;
      return 0;
   }
   case GPUP_OP_CREATECONTEXTVIRTUAL: {
      struct d3dkmt_createcontextvirtual *c = p;
      created++;
      assert(c->priv_drv_data_size == sizeof(struct arl_context));
      if (reject_preferred && c->node_ordinal == 4) return -1;
      c->context.v = 55;
      return 0;
   }
   default: assert(!"unexpected hardware operation"); return -1;
   }
}

int main(void) {
   vendor = 0x8086;
   device_id = GPUP_VALIDATED_DEVICE;
   assert(!open_backend(33, NULL));
   adapters = 2;
   assert(!open_backend(33, NULL) && closed == 2);
   adapters = 1;
   device_id++;
   assert(!open_backend(33, NULL) && closed == 3);
   device_id--;
   vendor++;
   assert(!open_backend(33, NULL) && closed == 4);
   vendor--;
   const struct gpup_backend *hw = open_backend(33, NULL);
   assert(hw == gpup_lookup(vendor, device_id) && closed == 5);
   assert(!gpup_lookup(hw->vendor, hw->device | 0x10000));
   assert(hw->intel->device_id == hw->device &&
          strtoul(hw->compiler_device, NULL, 0) == hw->device);
   assert(gpup_range(hw, hw->address_limit-UNIT, UNIT));
   assert(!gpup_range(hw, hw->address_limit-UNIT+1, UNIT));
   assert(!gpup_range(hw, 1, UINT64_MAX));
   assert(!gpup_range(hw, 0, UNIT));
   assert(!gpup_range(hw, UNIT, 0));

   struct gpup_metadata nodes[GPUP_NODE_LIMIT]={0};
   for (unsigned j=0;j<arl_routes.count;j++) {
      const struct gpup_route *r=&arl_routes.routes[j];
      struct gpup_metadata *m=nodes+r->ordinal;
      m->engine=r->type; m->gpu_mmu=1; m->ordinal=r->ordinal;
      if (r->name) memcpy(m->name,r->name,sizeof gpup_compute_name);
   }
   struct gpup_routes routes;
   assert(gpup_resolve(hw,nodes,&routes) && routes.count==arl_routes.count);
   for (unsigned j=0;j<arl_routes.count;j++) {
      const struct gpup_route *r=&arl_routes.routes[j];
      unsigned rank=(r->purpose==GPUP_DECODE && r->ordinal==1);
      assert(gpup_route_at(&routes,r->purpose,rank)->ordinal==r->ordinal);
   }
   const unsigned ordinal[] = {0, 2, 4, 1, 3, 5};
   for (unsigned i=0; i<GPUP_ENGINE_COUNT; i++) {
      const struct gpup_route *route = gpup_route_at(&routes, i, 0);
      assert(route && route->ordinal == ordinal[i]);
      struct gpup_metadata m = {.ordinal=route->ordinal, .engine=route->type, .gpu_mmu=1};
      if (i == GPUP_COMPUTE) {
         assert(!gpup_matches(route, &m));
         memcpy(m.name, gpup_compute_name, sizeof gpup_compute_name);
      }
      assert(gpup_matches(route, &m));
      m.gpu_mmu=0;
      assert(!gpup_matches(route, &m));
      m.gpu_mmu=1;
      m.ordinal++;
      assert(!gpup_matches(route, &m));
      m.ordinal--;
      m.engine++;
      assert(!gpup_matches(route, &m));

      uint32_t id=123;
      struct arl_context ctx;
      struct arl_header hdr;
      struct gpup_record out;
      arl_pack_context(&ctx, i, 42, &id);
      assert(hw->context(&out, i, 42, &id) == sizeof ctx);
      assert(!memcmp(&ctx, out.bytes, sizeof ctx));
      arl_pack_header(&hdr, i, 0x123456789ull, 0xabcdef012ull);
      assert(hw->header(&out, i, 0x123456789ull, 0xabcdef012ull) == sizeof hdr);
      assert(!memcmp(&hdr, out.bytes, sizeof hdr));
   }
   assert(!gpup_route_at(&routes, GPUP_ENGINE_COUNT, 0));
   assert(!gpup_route_at(&routes, GPUP_ENCODE, 1));
   assert(!gpup_route_at(&routes, GPUP_DECODE, 2));
   struct gpu g = {.fd=33, .hw=hw, .routes=routes};
   assert(!create_queue(&g, GPUP_DECODE, &g.context, &g.node));
   assert(g.node == 4 && created == 1 && meta == 1);
   reject_preferred = true;
   assert(!create_queue(&g, GPUP_DECODE, &g.context, &g.node));
   assert(g.node == 1 && created == 3 && meta == 3);
   invalid_type = true;
   assert(create_queue(&g, GPUP_DECODE, &g.context, &g.node) < 0);
   assert(created == 3 && meta == 5);
   assert(create_queue(&g, GPUP_ENGINE_COUNT, &g.context, &g.node) < 0 && meta == 5);
   puts("backend: PCI, range, metadata, context, header, fallback and rejection passed");
   return 0;
}
