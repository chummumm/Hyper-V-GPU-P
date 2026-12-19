// SPDX-License-Identifier: MIT
// Uncompressed Y/Tile4 NV12/P010 <-> linear. See IGT lib/veboxcopy_gen12.c.
// Allocate both surfaces with identical pitch and luma/chroma offset.
#pragma once
static int convert_tiling(struct gpu *g, uintptr_t src, uintptr_t dst, unsigned w, unsigned h,
                  unsigned pitch, unsigned uv_rows, bool ten, bool upload) {
   if (g->purpose != GPUP_PROCESS || g->failed || g->pending || !src || !dst || src == dst ||
       ((src | dst) & 4095) || !w || !h || (w | h) & 1 || w > 3840 || h > 2160 ||
       pitch < w * (ten ? 2 : 1) || pitch > 8192 || pitch % 128 ||
       uv_rows < h || uv_rows > 2176 || uv_rows % 32)
      return -1;
   uint32_t *p = (void *)g->mem;
   for (unsigned i = 0; i < 2; i++) {
      uint32_t state[9] = {
         0x74000007u, i, ((w - 1) << 4) | ((h - 1) << 18),
         ((ten ? 12u : 4u) << 27) | (1u << 20) | ((pitch - 1) << 3) | (i == (unsigned)upload ? 3 : 0),
         uv_rows, 0, 0, pitch - 1, 0
      };
      memcpy(p + 9*i, state, sizeof state);
   }
   // Gen12 TileWalk + TiledSurface and Tile4 TileMode both encode as 3.
   // No compression. Use platform blitter MOCS for Tile4, default on TGL.
   unsigned ver = g->hw->family->verx10;
   unsigned attr = ver == 120 ? 0 : ver == 125 ? 9 << 1 : 1 << 1;
   uint32_t convert[5] = {0x74010003u, src | attr, src >> 32, dst | attr, dst >> 32};
   memcpy(p + 18, convert, sizeof convert);
   return run_hw(g, 23);
}

static int detile(struct gpu *g, uintptr_t src, uintptr_t dst, unsigned w, unsigned h,
                  unsigned pitch, unsigned uv_rows, bool ten) {
   return convert_tiling(g,src,dst,w,h,pitch,uv_rows,ten,false);
}
