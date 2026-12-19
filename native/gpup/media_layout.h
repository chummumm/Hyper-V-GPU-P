// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>

#include <drm_fourcc.h>

__attribute__((visibility("hidden"))) uint64_t gpup_modifier_for_fd(int fd);

static inline uint64_t gpup_video_modifier(unsigned verx10) {
   return verx10 == 120 ? I915_FORMAT_MOD_Y_TILED : I915_FORMAT_MOD_4_TILED;
}

// Both layouts use 128-byte by 32-line tiles. Y uses 16-byte columns
// while Tile4 also permutes groups of four lines. x is a byte coordinate.
static inline unsigned gpup_tiled_byte(unsigned verx10, unsigned pitch, unsigned x, unsigned y) {
   unsigned base = y/32*pitch*32 + x/128*4096;
   if (verx10 == 120)
      return base + x%128/16*512 + y%32*16 + x%16;
   return base + y%32/8*1024 + y%8/4*256 + y%4*16 +
          x%128/64*512 + x%64/16*64 + x%16;
}

// Single-object Y / Tile4. Both planes must have complete tile rows in bounds.
// Width/height may describe a visible crop of a larger allocation.
static inline bool gpup_tiled_layout(unsigned w, unsigned h, bool ten, unsigned pitch,
                                     unsigned uv, uint64_t size) {
   return w && h && w <= 3840 && h <= 2176 && !((w|h)&1) &&
          pitch >= w*(ten ? 2 : 1) && pitch <= 8192 && !(pitch%128) &&
          !(uv % (pitch*32)) && uv >= pitch*h &&
          (uint64_t)uv + pitch*((h/2+31)&~31u) <= size;
}
