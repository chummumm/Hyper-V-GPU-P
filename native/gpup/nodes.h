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
