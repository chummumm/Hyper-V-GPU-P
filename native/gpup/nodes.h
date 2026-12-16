// SPDX-License-Identifier: MIT
#pragma once
// d3dkmdt.h packs D3DKMT_NODEMETADATA at byte alignment, including
// the last two BOOLEAN fields. Normal C alignment adds two invalid bytes.
struct __attribute__((packed)) gpup_metadata {
   uint32_t ordinal, engine;
   uint16_t name[32];
   uint32_t flags;
   uint8_t gpu_mmu, io_mmu;
};
_Static_assert(sizeof(struct gpup_metadata) == 78, "D3DKMT_NODEMETADATA");

static int read_node(int fd, struct d3dkmthandle adapter, unsigned node,
                     struct gpup_metadata *m) {
   *m = (struct gpup_metadata){.ordinal = node};
   struct d3dkmt_queryadapterinfo q = {
      .adapter = adapter, .type = 25, // KMTQAITYPE_NODEMETADATA
      .private_data = (uintptr_t)m, .private_data_size = sizeof *m};
   return GPUP_CALL(fd, QUERYADAPTERINFO, &q);
}

// Intel 7D67 ordinals. A name or a nonzero ordinal alone is not a
// capability. Never route a video batch to a generic or reserved node.
static bool matches_node(const struct gpup_metadata *m, unsigned node) {
   static const unsigned types[] = {1, 2, 6, 4, 2, 0};
   static const uint16_t compute[] = {'C','o','m','p','u','t','e',0};
   return node < sizeof types / sizeof types[0] && m->ordinal == node &&
          m->gpu_mmu == 1 && m->engine == types[node] &&
          (node != 5 || !memcmp(m->name, compute, sizeof compute));
}
