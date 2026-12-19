// SPDX-License-Identifier: MIT
#pragma once
#include "hw.h"
#include "intel_devices.h"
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

enum gpup_video_impl { GPUP_VIDEO_NONE, GPUP_VIDEO_XELP, GPUP_VIDEO_XELPM,
                       GPUP_VIDEO_XE2, GPUP_VIDEO_XE3, GPUP_VIDEO_XE3P };
#include "intel_targets.h"
struct gpup_family {
   const char *platform_name, *graphics;
   enum gpup_platform platform;
   enum gpup_video_impl video;
   enum gpup_compute_binary binary;
   unsigned verx10;
};
struct gpup_backend {
   uint32_t vendor, device;
   const char *vendor_name, *compute_name, *compiler_device, *va_name;
   const struct gpup_family *family;
   const struct gpup_intel_info *intel;
   uint64_t address_limit;

   // Context and command payloads are opaque to the transport. Return byte
   // counts, zero on failure. The backend owns command encoding and padding.
   unsigned (*context)(struct gpup_record *, enum gpup_engine, uint32_t, const uint32_t *);
   unsigned (*header)(struct gpup_record *, enum gpup_engine, uint64_t, uint64_t);
   unsigned (*finish)(uint8_t *, unsigned, enum gpup_engine, unsigned, uint64_t);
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

// Routes belong to the opened adapter, never to a global PCI description.
// At most two (decode/encode, or render/compute) per host node.
struct gpup_routes {
   unsigned count;
   struct gpup_route routes[2 * GPUP_NODE_LIMIT];
};

static inline const struct gpup_route *gpup_route_at(const struct gpup_routes *map,
                                                     enum gpup_engine purpose, unsigned rank) {
   if (!map || (unsigned)purpose >= GPUP_ENGINE_COUNT) return NULL;
   for (unsigned i = 0; i < map->count; i++)
      if (map->routes[i].purpose == purpose && rank-- == 0) return &map->routes[i];
   return NULL;
}

static inline bool gpup_range(const struct gpup_backend *hw, uint64_t addr, uint64_t size) {
   return hw && addr && size && size <= hw->address_limit && addr <= hw->address_limit - size;
}

#include "arl_backend.h"

#include "intel_backend.h"
