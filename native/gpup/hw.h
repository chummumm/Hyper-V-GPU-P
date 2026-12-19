// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Logical purposes only. Do not cast a WDDM node ordinal to this type.
enum gpup_engine {
   GPUP_RENDER, GPUP_COPY, GPUP_DECODE, GPUP_ENCODE, GPUP_PROCESS, GPUP_COMPUTE,
   GPUP_ENGINE_COUNT
};

// Optional input to Mesa's Intel device-info initialization. Other graphics
// implementations must not initialize Iris/ANV with a guessed PCI ID.
struct gpup_intel_info {
   unsigned device_id, verx10, timestamp_hz, alignment, urb_kb;
   uint64_t gtt_size;
   unsigned slice_mask, subslice_mask, eu_count;
};
