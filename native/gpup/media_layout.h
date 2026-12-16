// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>

// Single-object Tile4. Both planes must have complete tile rows in bounds.
// Width/height may describe a visible crop of a larger allocation.
static inline bool gpup_tile4_layout(unsigned w, unsigned h, bool ten, unsigned pitch,
                                     unsigned uv, uint64_t size) {
   return w && h && w <= 3840 && h <= 2176 && !((w|h)&1) &&
          pitch >= w*(ten ? 2 : 1) && pitch <= 8192 && !(pitch%128) &&
          !(uv % (pitch*32)) && uv >= pitch*h &&
          (uint64_t)uv + pitch*((h/2+31)&~31u) <= size;
}
