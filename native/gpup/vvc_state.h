// SPDX-License-Identifier: MIT
#pragma once
// VVC parameters have a different lifetime from a VA buffer ID. Keep APS
// tables and reference geometry for the decoder context, never the display.
enum {
   VVC_SLICES = 64, VVC_COLS = 20, VVC_ROWS = 68, VVC_TILES = 440,
   VVC_AUX = 3 * UNIT + 26 * 2 * UNIT, // tables + external VVCP line/row/column stores
   VVC_INPUT = UNIT, VVC_STREAM_SIZE = 64 * UNIT,
   VVC_POOL = VVC_INPUT + VVC_STREAM_SIZE,
   VVC_WORDS = (UNIT - 64) / 4 - 16,
};
struct vvc_reference {
   uint16_t w, h;
   int32_t left, right, top, bottom, poc;
   uint16_t subpics;
   bool horizontal, vertical;
};
struct vvc_aps {
   uint8_t alf_mask, lmcs_mask, matrix_mask;
   VAAlfDataVVC alf[8];
   VALmcsDataVVC lmcs[4];
   VAScalingListVVC matrix[8];
};
struct vvc_request {
   unsigned param[SLOTS], count;
   unsigned slice[VVC_SLICES], data[VVC_SLICES];
};
struct vvc_context {
   struct vvc_request request;
   struct vvc_aps sets[2];
   unsigned active;
   struct vvc_reference pending, refs[MAX_SURFACES+1];
};

// Keep the last accepted APS and DPB geometry intact if construction or
// submission fails. The next frame always starts from the committed set.
static inline void vvc_commit(struct vvc_context *ctx, unsigned id) {
   ctx->active ^= 1;
   ctx->refs[id] = ctx->pending;
}

static inline unsigned vvc_aux_capacity(VABufferType type) {
   switch (type) {
   case VAAlfBufferType: return 8*sizeof(VAAlfDataVVC);
   case VALmcsBufferType: return 4*sizeof(VALmcsDataVVC);
   case VAIQMatrixBufferType: return 8*sizeof(VAScalingListVVC);
   case VASubPicBufferType: return VVC_SLICES*sizeof(VASubPicVVC);
   case VATileBufferType: return (VVC_COLS+VVC_ROWS)*sizeof(uint16_t);
   case VASliceStructBufferType: return VVC_SLICES*sizeof(VASliceStructVVC);
   default: return 0;
   }
}
static inline unsigned vvc_memory(unsigned w, unsigned h, unsigned *stride) {
   // Eight cache lines of temporal MV state per 64x64 region.
   *stride = align_to(((w+63)/64)*((h+63)/64)*512, UNIT);
   return VVC_POOL + MAX_SURFACES * *stride + VVC_AUX;
}
