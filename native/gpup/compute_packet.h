// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "intel_targets.h"

enum gpup_cs_program { GPUP_CS_PLANE, GPUP_CS_TILE, GPUP_CS_SQUARE,
                       GPUP_CS_VPP, GPUP_CS_COUNT };
__attribute__((visibility("hidden")))
unsigned gpup_build_kernel(enum gpup_compute_binary, unsigned, enum gpup_cs_program,
                           uint8_t *, unsigned, uintptr_t, uintptr_t, const uint32_t[4],
                           unsigned);

// Relative to the beginning of *one* in-flight slot. Never store a pointer
// into another slot here. BIND is also the Xe2+ context data allocation.
enum { CS_UNIT = 65536, SRC = CS_UNIT, DST = 2*CS_UNIT, SURF = 3*CS_UNIT,
       BIND = 4*CS_UNIT, DYN = 5*CS_UNIT, PARAM = 6*CS_UNIT, KERNEL = 7*CS_UNIT,
       CS_SLOT = 9*CS_UNIT, CS_MAX_PAYLOAD = 512 };
struct gpup_dispatch {
   uint8_t *mem;
   uint32_t span;
   const uint8_t *payload;
   unsigned bytes, simd, grfs, slm, barriers, id_bytes, bindings;
   uint32_t groups[3], local[3];
   bool sampler;
};
typedef unsigned (*gpup_walk_fn)(const struct gpup_dispatch *);
__attribute__((visibility("hidden"))) unsigned gfx12_walk(const struct gpup_dispatch *);
__attribute__((visibility("hidden"))) unsigned gfx125_walk(const struct gpup_dispatch *);
__attribute__((visibility("hidden"))) unsigned gfx20_walk(const struct gpup_dispatch *);
__attribute__((visibility("hidden"))) unsigned gfx30_walk(const struct gpup_dispatch *);
__attribute__((visibility("hidden"))) unsigned gfx35_walk(const struct gpup_dispatch *);

static inline gpup_walk_fn gpup_walker(unsigned ver) {
   switch (ver) {
   case 120: return gfx12_walk;
   case 125: return gfx125_walk;
   case 200: return gfx20_walk;
   case 300: return gfx30_walk;
   case 350: return gfx35_walk;
   default: return NULL;
   }
}
