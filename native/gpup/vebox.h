// SPDX-License-Identifier: MIT
// Uncompressed Tile4 NV12/P010 -> linear. See IGT lib/veboxcopy_gen12.c.
// Allocate both surfaces with identical pitch and luma/chroma offset.
#pragma once
static int detile(struct gpu *g, uintptr_t src, uintptr_t dst, unsigned w, unsigned h,
                  unsigned pitch, unsigned uv_rows, bool ten) {
   if (g->node != 3 || g->failed || g->pending || !src || !dst || src == dst ||
       ((src | dst) & 4095) || !w || !h || (w | h) & 1 || w > 3840 || h > 2160 ||
       pitch < w * (ten ? 2 : 1) || pitch > 8192 || pitch % 128 ||
       uv_rows < h || uv_rows > 2176 || uv_rows % 32)
      return -1;
   uint32_t *p = (void *)g->mem;
   for (unsigned i = 0; i < 2; i++) {
      uint32_t state[9] = {
         0x74000007u, i, ((w - 1) << 4) | ((h - 1) << 18),
         ((ten ? 12u : 4u) << 27) | (1u << 20) | ((pitch - 1) << 3) | (i ? 0 : 3),
         uv_rows, 0, 0, pitch - 1, 0
      };
      memcpy(p + 9*i, state, sizeof state);
   }
   // MOCS 9, no compression or auxiliary addresses.
   uint32_t convert[5] = {0x74010003u, src | 18, src >> 32, dst | 18, dst >> 32};
   memcpy(p + 18, convert, sizeof convert);
   return run_hw(g, 23);
}
