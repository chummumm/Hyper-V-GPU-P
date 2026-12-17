// SPDX-License-Identifier: MIT
// VP9 PAK compressed-header input. This is not a complete encoder.
// Layout: Intel media-driver, Vp9EncodeHpu::PutDataForCompressedHdr and
// encode_vp9_hpu.h (see VP9-NOTICES.txt).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <va/va.h>

enum { VP9_PAK_BYTES = 2048 };

// Four bits per bin: valid, literal, probability (128 or 252), value.
// A zero update decision preserves the probability at its initial value.
static inline void vp9_pak_bins(uint8_t *dst, unsigned start, unsigned count,
                                unsigned stride, unsigned literal) {
   for (unsigned i=0; i<count; i++) {
      unsigned bin=start+i*stride;
      dst[bin/2] |= literal << (4*(bin&1));
   }
}

static inline bool vp9_pak_header(uint8_t *dst, size_t bytes,
                                  const VAEncPictureParameterBufferVP9 *p) {
   if (!dst || !p || bytes<VP9_PAK_BYTES) return false;
   const __typeof__(p->pic_flags.bits) f=p->pic_flags.bits;
   const __typeof__(p->ref_flags.bits) refs=p->ref_flags.bits;
   // Static probability mode, selectable transforms, single prediction.
   // Refresh requires adapting the following frame's context from counts.
   if (f.refresh_frame_context || f.lossless_mode || !p->luma_ac_qindex ||
       f.segmentation_enabled || f.comp_prediction_mode || f.mcomp_filter_type>4 ||
       f.super_frame_flag || p->skip_frame_flag) return false;
   memset(dst,0,VP9_PAK_BYTES);
   vp9_pak_bins(dst,0,3,1,11);       // TX_MODE_SELECT
   vp9_pak_bins(dst,3,12,2,7);       // transform probability updates
   vp9_pak_bins(dst,27,4,793,3);     // one no-update flag per coefficient size
   vp9_pak_bins(dst,3199,3,2,7);     // skip probabilities
   if (!f.frame_type || f.intra_only) return true;

   vp9_pak_bins(dst,3205,21,2,7);    // inter modes
   if (f.mcomp_filter_type==4) vp9_pak_bins(dst,3247,8,2,7);
   vp9_pak_bins(dst,3263,4,2,7);     // intra or inter
   if (refs.ref_last_sign_bias!=refs.ref_gf_sign_bias ||
       refs.ref_last_sign_bias!=refs.ref_arf_sign_bias)
      vp9_pak_bins(dst,3271,1,1,3);  // explicitly select single prediction
   vp9_pak_bins(dst,3283,10,2,7);    // single reference
   vp9_pak_bins(dst,3313,36,2,7);    // intra modes
   vp9_pak_bins(dst,3385,48,2,7);    // partition tree
   vp9_pak_bins(dst,3481,65,8,7);    // 3 joints, 2*22 components, 2*9 fractions
   if (f.allow_high_precision_mv) vp9_pak_bins(dst,4001,4,8,7);
   return true;
}
