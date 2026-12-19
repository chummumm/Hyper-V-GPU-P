// SPDX-License-Identifier: MIT
#pragma once
// Separate graphics IP, media command format and the ocloc target. For
// instance ARL-H and ARL-S use the same genxml but have different ISA.
#define GPUP_INTEL_FAMILIES(X) \
   X(ARLS, "Xe-LPG",  125, XELPM, MTLU) \
   X(ARLU, "Xe-LPG",  125, XELPM, MTLU) \
   X(MTLU, "Xe-LPG",  125, XELPM, MTLU) \
   X(MTLH, "Xe-LPG",  125, XELPM, MTLH) \
   X(ARLH, "Xe-LPG+", 125, XELPM, ARLH) \
   X(TGL,  "Xe-LP",   120, XELP,  TGL) \
   X(RKL,  "Xe-LP",   120, XELP,  RKL) \
   X(ADLS, "Xe-LP",   120, XELP,  ADLS) \
   X(ADLP, "Xe-LP",   120, XELP,  ADLP) \
   X(ADLN, "Xe-LP",   120, XELP,  ADLN) \
   X(RPLS, "Xe-LP",   120, XELP,  ADLS) \
   X(RPLP, "Xe-LP",   120, XELP,  ADLP) \
   X(LNL,  "Xe2",     200, XE2,   LNL) \
   X(PTLH, "Xe3",     300, XE3,   PTLH) \
   X(PTLU, "Xe3",     300, XE3,   PTLU) \
   X(WCL,  "Xe3",     300, XE3,   WCL) \
   X(NVLS, "Xe3",     300, XE3P,  NVLS) \
   X(NVLU, "Xe3",     300, XE3P,  NVLU) \
   X(NVLP, "Xe3P",    350, XE3P,  NVLP)

#define GPUP_FAMILY(chip, gfx, ver, media, target) \
   _Static_assert(GPUP_BINARY_VER_##target == ver, "Intel compute target mismatch"); \
   static const char *const gpup_compiler_##chip = gpup_target_##target; \
   enum { GPUP_VER_##chip = ver }; \
   static const struct gpup_family family_##chip = { \
      #chip, gfx, GPUP_##chip, GPUP_VIDEO_##media, GPUP_BIN_##target, ver \
   };
GPUP_INTEL_FAMILIES(GPUP_FAMILY)
#undef GPUP_FAMILY

// Zero masks preserve Mesa's platform topology instead of copying the
// validated desktop's four DSS onto every SKU. 46D1 has 24 EUs on two DSS.
// Gen125+ Mesa stubs carry a 768 KiB URB before HWCONFIG. Use the
// conservative guest budget (192 KiB per slice) on this interface, not
// the simulator size. Neither the budget nor the aperture is HWCONFIG.
#define GPUP_DEVICE(id, chip, jit) { \
   .vendor = 0x8086, .device = id, .vendor_name = "Intel", \
   .family = &family_##chip, .address_limit = 1ull << 47, \
   .compiler_device = (jit) ? #id : gpup_compiler_##chip, \
   .compute_name = "Intel " #chip " " #id " GPU-P Compute", \
   .va_name = "Intel " #chip " " #id " via GPU-P DRM (experimental)", \
   .intel = &(const struct gpup_intel_info) { \
      .device_id = id, .verx10 = GPUP_VER_##chip, .timestamp_hz = 19200000, \
      .alignment = 65536, .gtt_size = 1ull << 40, \
      .urb_kb = GPUP_VER_##chip == 120 ? 0 : 192, \
      .slice_mask = id == GPUP_VALIDATED_DEVICE || id == 0x46d1, \
      .subslice_mask = id == GPUP_VALIDATED_DEVICE ? 15 : id == 0x46d1 ? 3 : 0, \
      .eu_count = id == GPUP_VALIDATED_DEVICE ? 64 : id == 0x46d1 ? 24 : 0, \
   }, \
   .context = arl_context_record, .header = arl_header_record, \
   .finish = arl_finish, .completed = arl_completed, \
},
static const struct gpup_backend gpup_devices[] = { GPUP_INTEL_DEVICES(GPUP_DEVICE) };
#undef GPUP_DEVICE

// Media features are SKU-specific. Wildcat Lake shares the graphics IP
// and much of the media command layout with PTL, but has no VVCP.
// Intel media-driver 26.3.5, media_sku_wa_{lnl,ptl,nvl}.cpp.
static inline bool gpup_vvc_decode(const struct gpup_backend *hw) {
   if (!hw) return false;
   switch (hw->family->video) {
   case GPUP_VIDEO_XE2: case GPUP_VIDEO_XE3P: return true;
   case GPUP_VIDEO_XE3: return hw->family->platform != GPUP_WCL;
   default: return false;
   }
}

// The IGT render kernels target Xe-LPG. Xe-LPG+ has a distinct ocloc
// target even though both platforms use the Gen125 command definitions.
static inline bool gpup_has_lpg_shaders(const struct gpup_backend *hw) {
   return hw && (hw->family->binary == GPUP_BIN_MTLU || hw->family->binary == GPUP_BIN_MTLH);
}

static inline const struct gpup_backend *gpup_lookup(uint32_t vendor, uint32_t device) {
   if (vendor != 0x8086) return NULL;
   for (unsigned i = 0; i < sizeof gpup_devices / sizeof *gpup_devices; i++)
      if (gpup_devices[i].device == device)
         return &gpup_devices[i];
   return NULL;
}

static const uint16_t gpup_compute_name[] = {'C','o','m','p','u','t','e',0};
static inline void gpup_add_route(struct gpup_routes *map, enum gpup_engine purpose,
                                  const struct gpup_metadata *node) {
   if (map->count >= sizeof map->routes / sizeof *map->routes) return;
   map->routes[map->count++] = (struct gpup_route) {
      purpose, node->ordinal, node->engine, node->engine ? NULL : gpup_compute_name
   };
}

// Route by function, including on hosts that renumber or omit engines.
// Prefer a separate encode node, otherwise reserve the first VCS for encode
// and prefer a second one for decode. Never retry a submitted command.
static inline bool gpup_resolve(const struct gpup_backend *hw,
                                const struct gpup_metadata nodes[GPUP_NODE_LIMIT],
                                struct gpup_routes *map) {
   *map = (struct gpup_routes){0};
   if (!hw) return false;
   const struct gpup_metadata *render = NULL, *encode = NULL, *first = NULL;
   for (unsigned i = 0; i < GPUP_NODE_LIMIT; ++i) {
      const struct gpup_metadata *m = &nodes[i];
      if (m->ordinal != i) continue;
      switch (gpup_classify_node(i, m->engine, m->name, m->gpu_mmu)) {
      case GPUP_NODE_RENDER:
         if (!render) { render = m; gpup_add_route(map, GPUP_RENDER, m); }
         break;
      case GPUP_NODE_COPY:
         if (!gpup_route_at(map, GPUP_COPY, 0)) gpup_add_route(map, GPUP_COPY, m);
         break;
      case GPUP_NODE_COMPUTE:
         if (hw->family->verx10 >= 125) gpup_add_route(map, GPUP_COMPUTE, m);
         break;
      case GPUP_NODE_ENCODE:
         if (!encode) encode = m;
         break;
      case GPUP_NODE_CODEC:
      case GPUP_NODE_VCS:
         if (!first) first = m;
         else gpup_add_route(map, GPUP_DECODE, m);
         break;
      case GPUP_NODE_VECS:
         gpup_add_route(map, GPUP_PROCESS, m);
         break;
      }
   }
   if (first) gpup_add_route(map, GPUP_DECODE, first);
   if (encode || first) gpup_add_route(map, GPUP_ENCODE, encode ? encode : first);
   if (render && !gpup_route_at(map, GPUP_COMPUTE, 0))
      gpup_add_route(map, GPUP_COMPUTE, render);
   return map->count != 0;
}
