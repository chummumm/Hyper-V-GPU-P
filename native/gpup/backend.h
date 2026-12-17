// SPDX-License-Identifier: MIT
#pragma once
#include "hw.h"
#include <stdbool.h>
#include <string.h>

// A route is usable only when the current host reports matching metadata.
// Multiple entries for one purpose are tried in order, at queue creation only.
struct gpup_route {
   enum gpup_engine purpose;
   unsigned ordinal, type;
   const uint16_t *name;
};

struct gpup_record {
   _Alignas(8) uint8_t bytes[256];
};

enum gpup_video_impl { GPUP_VIDEO_NONE, GPUP_VIDEO_ARL };
struct gpup_backend {
   uint32_t vendor, device;
   const char *vendor_name, *compute_name, *compiler_device, *va_name;
   enum gpup_video_impl video;
   const struct gpup_intel_info *intel;
   uint64_t address_limit;
   const struct gpup_route *routes;
   unsigned route_count;

   // Context and command payloads are opaque to the transport. Return byte
   // counts, zero on failure. The backend owns command encoding and padding.
   unsigned (*context)(struct gpup_record *, unsigned, uint32_t, const uint32_t *);
   unsigned (*header)(struct gpup_record *, unsigned, uint64_t, uint64_t);
   unsigned (*finish)(uint8_t *, unsigned, unsigned, unsigned, uint64_t);
   bool (*completed)(const volatile uint32_t *, uint64_t);
};

static inline bool gpup_matches(const struct gpup_route *route, const struct gpup_metadata *m) {
   if (m->ordinal != route->ordinal || m->engine != route->type || m->gpu_mmu != 1)
      return false;
   if (!route->name) return true;
   for (unsigned i = 0; i < sizeof m->name / sizeof m->name[0]; ++i) {
      if (m->name[i] != route->name[i]) return false;
      if (!m->name[i]) return true;
   }
   return false;
}

static inline const struct gpup_route *gpup_route_at(const struct gpup_backend *hw,
                                                     enum gpup_engine purpose, unsigned rank) {
   if (!hw || (unsigned)purpose >= GPUP_ENGINE_COUNT) return NULL;
   for (unsigned i = 0; i < hw->route_count; i++)
      if (hw->routes[i].purpose == purpose && rank-- == 0) return &hw->routes[i];
   return NULL;
}

static inline bool gpup_range(const struct gpup_backend *hw, uint64_t addr, uint64_t size) {
   return hw && addr && size && size <= hw->address_limit && addr <= hw->address_limit - size;
}

#include "arl_backend.h"

// Exact matches only. Never fall through to the first backend on unknown PCI
// identities. Registration does not enable another vendor's graphics or VA.
static inline const struct gpup_backend *gpup_lookup(uint32_t vendor, uint32_t device) {
   static const struct gpup_backend *const backends[] = { &arl_backend };
   for (unsigned i = 0; i < sizeof backends / sizeof backends[0]; ++i) {
      const struct gpup_backend *hw = backends[i];
      if (hw->vendor == vendor && hw->device == device) return hw;
   }
   return NULL;
}
