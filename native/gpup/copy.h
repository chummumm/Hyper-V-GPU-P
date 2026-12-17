// SPDX-License-Identifier: MIT
// Xe-LPG linear XY_FAST_COPY_BLT and VEBOX_TILING_CONVERT. Field layouts
// follow IGT 2.0 lib/intel_blt.c and lib/veboxcopy_gen12.c (Intel, MIT).
#pragma once
// Linear system memory. Pitch and both addresses are 64-byte aligned.
// Caller checks ranges and non-overlap, and owns the common device.
static int linear_copy(struct gpu *g, uintptr_t from, uintptr_t to, uint32_t size) {
   if (!size || ((from | to | size) & 63) || size > 32u * 1024 * 1024)
      return -1;
   uint32_t *p = (void *)g->mem;
   unsigned n = 0;
   while (size) {
      unsigned pitch = size < 4096 ? size : 4096;
      unsigned rows = size / pitch;
      uint32_t cmd[10] = {
         0x50800008u, 0x33000000u | pitch, 0, (rows << 16) | (pitch / 4),
         to, to >> 32, 0, pitch, from, from >> 32
      };
      memcpy(p + n, cmd, sizeof cmd);
      n += 10;
      size -= rows * pitch;
      from += rows * pitch;
      to += rows * pitch;
   }
   return submit_on(g, n, GPUP_COPY) ? -1 : complete_hw(g);
}
