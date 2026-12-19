// SPDX-License-Identifier: MIT
#pragma once
// Compile the same codec logic against each matching Mesa genxml. Do not
// cast packet structs between generations, even when opcodes coincide.
#include "mfx.h"
#include "hcp.h"
#include "vp9.h"
#include "av1.h"
#include "encoder_state.h"
#include "avc_batch.h"
#include "hevc_batch.h"
#include "vp9_batch.h"
#if GFX_VERx10 >= 125
#include "av1_batch.h"
#endif

#if GFX_VERx10 >= 200
#include "vvc.h"
#endif

struct gpup_packets {
   unsigned (*decode_vvc)(struct session *, unsigned *);
   __typeof__(decode) *decode_avc;
   __typeof__(hevc_decode) *decode_hevc;
   __typeof__(vp9_decode) *decode_vp9;
   __typeof__(av1_decode) *decode_av1;
   __typeof__(encode_batch) *encode_avc;
   __typeof__(hevc_batch) *encode_hevc;
   __typeof__(vp9_batch) *encode_vp9;
   unsigned (*encode_av1)(struct gpup_encoder *, uintptr_t, const struct av1_enc_request *, bool);
};
extern const struct gpup_packets gfx12_packets, gfx125_packets, gfx20_packets, gfx30_packets, gfx35_packets;
__attribute__((visibility("hidden")))
const struct gpup_packets genX(packets) = {
#if GFX_VERx10 >= 200
   .decode_vvc = vvc_decode,
#endif
   .decode_avc = decode, .decode_hevc = hevc_decode, .decode_vp9 = vp9_decode,
   .decode_av1 = av1_decode, .encode_avc = encode_batch, .encode_hevc = hevc_batch,
#if GFX_VERx10 != 200
   // Lunar Lake exposes VP9 decode only (Intel media-driver codec matrix).
   .encode_vp9 = vp9_batch,
#endif
#if GFX_VERx10 >= 125
   .encode_av1 = av1_batch,
#endif
};

static inline const struct gpup_packets *packets_for(enum gpup_video_impl media) {
   switch (media) {
   case GPUP_VIDEO_XELP: return &gfx12_packets;
   case GPUP_VIDEO_XELPM: return &gfx125_packets;
   case GPUP_VIDEO_XE2: return &gfx20_packets;
   case GPUP_VIDEO_XE3: return &gfx30_packets;
   case GPUP_VIDEO_XE3P: return &gfx35_packets;
   default: return NULL;
   }
}
