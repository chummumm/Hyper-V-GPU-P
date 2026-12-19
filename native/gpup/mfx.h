// SPDX-License-Identifier: MIT
// H.264 short format. See Mesa genX_cmd_video.c, anv_h264_decode_video.
#define __gen_address_type uint64_t
#define __gen_user_data struct bounds
struct bounds {
   uint64_t base, span;
   const struct gpup_frame *frames;
   uint64_t encoder_input;
};
static inline uint64_t combine_media_address(struct bounds *b, void *location, uint64_t a,
                                             uint32_t delta) {
   assert((uintptr_t)location >= b->base && (uintptr_t)location < b->base + VIDEO_MARKER);
   bool ok = !a || a == b->encoder_input || (a >= b->base + UNIT && a < b->base + b->span);
   for (unsigned id = 1; b->frames && !ok && id <= MAX_SURFACES; id++)
      ok = a == b->frames[id].addr;
   assert(ok && !(a & (UNIT - 1)));
   return a + delta;
}
#define __gen_combine_address combine_media_address
#include <intel/genxml/gen_macros.h>
#if GFX_VERx10 == 120
#include "gen120_video_pack.h"
#elif GFX_VERx10 == 125
#include "gen125_video_pack.h"
#elif GFX_VERx10 == 200
#include "gen200_video_pack.h"
#elif GFX_VERx10 == 300
#include "gen300_video_pack.h"
#elif GFX_VERx10 == 350
#include "gen350_video_pack.h"
#else
#error Unsupported media IP
#endif
// Shared system pages. Match Mesa isl_device_setup_mocs for uncached
// access on Gen12 and the common external/internal index on Xe2 and later.
#if GFX_VERx10 == 120
#define MEDIA_TILE_MODE TRMODE_NONE
#define MEDIA_MOCS (3u << 1)
#else
#define MEDIA_TILE_MODE TRMODE_TILEF
#define MEDIA_MOCS (GFX_VERx10 == 125 ? 5u << 1 : 1u << 1)
#endif
/* Xe-LPM+ uses VDEnc surface code 3 for P010 references. Mesa 26.3
 * names this code in the shared table but lacks the VDENC-specific alias. */
#ifndef VDENC_P010_VARIANT
#define VDENC_P010_VARIANT P010Variant
#endif
_Static_assert(VDENC_P010_VARIANT == 3, "unexpected Xe-LPM+ P010 reference format");
#define EMIT(cmd, v, ...)                                                                               \
   do {                                                                                                 \
      struct GENX(cmd) v = {GENX(cmd##_header)};                                                  \
      __VA_ARGS__;                                                                                      \
      assert(dw + GENX(cmd##_length) <= storage + VIDEO_WORDS);                                             \
      GENX(cmd##_pack)(&bounds, dw, &v);                                                             \
      dw += GENX(cmd##_length);                                                                      \
   } while (0)
static uint64_t surf_addr(struct session *s, unsigned id) {
   assert(id && id <= MAX_SURFACES);
   assert(s->frames[id].addr);
   if (id!=s->target) s->dec.reads |= UINT32_C(1) << (id-1);
   return s->frames[id].addr;
}
static uint64_t mv_addr(struct session *s, unsigned id) {
   assert(id && id <= MAX_SURFACES);
   return (uintptr_t)s->gpu.mem + s->dec.depth * POOL + (id - 1) * s->stride;
}
// After a seek FFmpeg can put a gap picture in the DPB before the first
// non-IDR I picture. It has a VA surface ID but no decoded pixels or MV data.
// Drop unused placeholders. Never give MFX an address for a missing reference.
static bool avc_uses_reference(const VASliceParameterBufferH264 *sl, unsigned id) {
   if (sl->slice_type==2) return false;
   if (sl->slice_type>2 || sl->num_ref_idx_l0_active_minus1>15 ||
       sl->num_ref_idx_l1_active_minus1>15) return true;
   for (unsigned i=0; i<=sl->num_ref_idx_l0_active_minus1; i++)
      if (sl->RefPicList0[i].picture_id==id) return true;
   if (sl->slice_type==1)
      for (unsigned i=0; i<=sl->num_ref_idx_l1_active_minus1; i++)
         if (sl->RefPicList1[i].picture_id==id) return true;
   return false;
}
static unsigned decode(struct session *s, const VAPictureParameterBufferH264 *p,
                       const VAIQMatrixBufferH264 *q, const VASliceParameterBufferH264 *sl) {
   VAPictureH264 ref[16];
   unsigned refs = 0;
   for (unsigned n=0; n<16; n++) {
      const VAPictureH264 *pic=&p->ReferenceFrames[n];
      if (pic->flags & VA_PICTURE_H264_INVALID) break;
      unsigned id=pic->picture_id;
      if (!decode_reference(s,id)) {
         if (!id || id>MAX_SURFACES || id==s->target || !s->used[id] || s->valid[id])
            return 0;
         for (unsigned i=0; i<s->ns; i++) {
            const VASliceParameterBufferH264 *part=(void *)s->b[s->sl[i]].data;
            if (!part || avc_uses_reference(part,id)) return 0;
         }
         continue;
      }
      ref[refs++]=*pic;
   }
   if (p->CurrPic.picture_id != s->target || p->bit_depth_luma_minus8 || p->bit_depth_chroma_minus8 ||
       p->seq_fields.bits.chroma_format_idc != 1 || !p->seq_fields.bits.frame_mbs_only_flag ||
       p->pic_fields.bits.field_pic_flag || p->seq_fields.bits.pic_order_cnt_type == 1 ||
       (p->picture_width_in_mbs_minus1 + 1u) * 16 != s->width ||
       (p->picture_height_in_mbs_minus1 + 1u) * 16 != s->height || sl->first_mb_in_slice ||
       sl->slice_type > 2 || (sl->slice_type != 2 && !refs) || sl->num_ref_idx_l0_active_minus1 > 15 ||
       sl->num_ref_idx_l1_active_minus1 > 15)
      return 0;
   unsigned start[MAX_SLICES], len[MAX_SLICES], pos = 0, previous = 0;
   for (unsigned n = 0; n < s->ns; n++) {
      const VASliceParameterBufferH264 *param = (void *)s->b[s->sl[n]].data;
      const struct buffer *data = &s->b[s->input[n]];
      if (!param || !data->data || param->slice_data_flag != VA_SLICE_DATA_FLAG_ALL ||
          param->slice_data_offset || param->slice_data_size != data->bytes ||
          param->slice_type != sl->slice_type || (n && previous >= param->first_mb_in_slice) ||
          param->first_mb_in_slice >= s->width / 16 * (s->height / 16) || data->bytes < 3 ||
          data->bytes > POOL - INPUT - 4096 - pos ||
          ((data->data[0] & 31) != 1 && (data->data[0] & 31) != 5))
         return 0;
      previous = param->first_mb_in_slice;
      start[n] = pos;
      len[n] = data->bytes;
      memcpy(decode_batch(s) + INPUT + pos, data->data, data->bytes);
      pos += data->bytes;
   }
   memset(decode_batch(s) + INPUT + pos, 0, 4096);
   uint64_t base = (uintptr_t)decode_batch(s);
   uint32_t *storage = (uint32_t *)decode_batch(s);
   uint32_t *dw = storage;
   struct bounds bounds = {base, (s->gpu.span - s->dec.offset), s->frames, 0};
   // ARL MOCS 5 is uncached system memory. See Mesa isl_device_setup_mocs.
   struct GENX(MEMORYADDRESSATTRIBUTES) sysmem = {.MOCS = MEDIA_MOCS};
   EMIT(MI_FLUSH_DW, f, f.DWordLength = 2; f.VideoPipelineCacheInvalidate = 1);
   EMIT(MI_FORCE_WAKEUP, power, power.MFXPowerWellControl = 1; power.MaskBits = 768);
   EMIT(MFX_WAIT, w, w.MFXSyncControlFlag = 1);
   EMIT(MFX_PIPE_MODE_SELECT, p, p.StandardSelect = SS_AVC; p.CodecSelect = Decode;
        p.DecoderShortFormatMode = ShortFormatDriverInterface; p.DecoderModeSelect = VLDMode;
        p.PostDeblockingOutputEnable = 1);
   EMIT(MFX_WAIT, w, w.MFXSyncControlFlag = 1);
   EMIT(MFX_SURFACE_STATE, ss, ss.Width = s->width - 1; ss.Height = s->height - 1;
        ss.SurfaceFormat = PLANAR_420_8; ss.InterleaveChroma = 1; ss.SurfacePitch = s->pitch - 1;
        ss.TiledSurface = 1; ss.TileWalk = TW_YMAJOR; ss.YOffsetforUCb = ss.YOffsetforVCr = s->uv);
   EMIT(MFX_PIPE_BUF_ADDR_STATE, b, b.PostDeblockingDestinationAddress = surf_addr(s, s->target);
        b.IntraRowStoreScratchBufferAddress = base + UNIT;
        b.DeblockingFilterRowStoreScratchAddress = base + 2 * UNIT;
        b.PreDeblockingDestinationAttributes = b.PostDeblockingDestinationAttributes =
            b.IntraRowStoreScratchBufferAttributes = b.DeblockingFilterRowStoreScratchAttributes =
                b.MBStatusBufferAttributes = b.MBILDBStreamOutBufferAttributes =
                    b.SecondMBILDBStreamOutBufferAttributes = b.ScaledReferenceSurfaceAttributes =
                        b.OriginalUncompressedPictureSourceAttributes =
                            b.StreamOutDataDestinationAttributes = b.ReferencePictureAttributes = sysmem;
        for (unsigned n = 0; n < refs; n++) b.ReferencePictureAddress[n] =
            surf_addr(s, ref[n].picture_id));
   EMIT(MFX_IND_OBJ_BASE_ADDR_STATE, i, i.MFXIndirectBitstreamObjectAddress = base + INPUT;
        i.MFXIndirectBitstreamObjectAttributes = i.MFXIndirectMVObjectAttributes =
            i.MFDIndirectITCOEFFObjectAttributes = i.MFDIndirectITDBLKObjectAttributes =
                i.MFCIndirectPAKBSEObjectAttributes = sysmem);
   EMIT(MFX_BSP_BUF_BASE_ADDR_STATE, b, b.BSDMPCRowStoreScratchBufferAddress = base + 3 * UNIT;
        b.MPRRowStoreScratchBufferAddress = base + 4 * UNIT;
        b.BSDMPCRowStoreScratchBufferAttributes = b.MPRRowStoreScratchBufferAttributes =
            b.BitplaneReadBufferAttributes = sysmem);
   EMIT(
       MFD_AVC_DPB_STATE, d, for (unsigned n = 0; n < refs; n++) {
          d.UsedforReference[n] = 3;
          d.LongTermFrame[n] = !!(ref[n].flags & VA_PICTURE_H264_LONG_TERM_REFERENCE);
          d.LTSTFrameNumberList[n] = ref[n].frame_idx;
       });
   // Temporal direct B slices use the picture ID stored with earlier MVs.
   // The DPB is reordered every frame, so its array index is not an ID.
   EMIT(MFD_AVC_PICID_STATE, ids,
        for (unsigned n = 0; n < 16; n++) ids.PictureID[n] = n < refs ? ref[n].picture_id - 1 : 0xffff);
   EMIT(MFX_AVC_IMG_STATE, i, i.FrameWidth = s->width / 16 - 1; i.FrameHeight = s->height / 16 - 1;
        i.FrameSize = (s->width / 16) * (s->height / 16); i.ImageStructure = FramePicture;
        i.FrameMBOnly = 1; i.Direct8x8Inference = p->seq_fields.bits.direct_8x8_inference_flag;
        i.ChromaFormatIDC = 1; i.TrellisQuantizationChromaDisable = true;
        i.WeightedBiPredictionIDC = p->pic_fields.bits.weighted_bipred_idc;
        i.WeightedPredictionEnable = p->pic_fields.bits.weighted_pred_flag;
        i.FirstChromaQPOffset = p->chroma_qp_index_offset;
        i.SecondChromaQPOffset = p->second_chroma_qp_index_offset;
        i._8x8IDCTTransformMode = p->pic_fields.bits.transform_8x8_mode_flag;
        i.ConstrainedIntraPrediction = p->pic_fields.bits.constrained_intra_pred_flag;
        i.NonReferencePicture = !p->pic_fields.bits.reference_pic_flag;
        i.EntropyCodingSyncEnable = p->pic_fields.bits.entropy_coding_mode_flag;
        i.NumberofReferenceFrames = refs;
        i.NumberofActiveReferencePicturesfromL0 = sl->num_ref_idx_l0_active_minus1 + 1;
        i.NumberofActiveReferencePicturesfromL1 = sl->num_ref_idx_l1_active_minus1 + 1;
        i.InitialQPValue = p->pic_init_qp_minus26;
        i.PicOrderPresent = p->pic_fields.bits.pic_order_present_flag;
        i.PicOrderCountType = p->seq_fields.bits.pic_order_cnt_type;
        i.DeblockingFilterControlPresent = p->pic_fields.bits.deblocking_filter_control_present_flag;
        i.RedundantPicCountPresent = p->pic_fields.bits.redundant_pic_cnt_present_flag;
        i.CurrentPictureFrameNumber = p->frame_num;
        i.Log2MaxFrameNumber = p->seq_fields.bits.log2_max_frame_num_minus4;
        if (!i.PicOrderCountType) i.Log2MaxPicOrderCountLSB =
            p->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4);
   static const unsigned matrix[] = {AVC_4x4_Intra_MATRIX, AVC_4x4_Inter_MATRIX, AVC_8x8_Intra_MATRIX,
                                     AVC_8x8_Inter_MATRIX};
   for (unsigned j = 0; j < (p->pic_fields.bits.transform_8x8_mode_flag ? 4u : 2u); j++)
      EMIT(
          MFX_QM_STATE, m, m.DWordLength = 16; m.AVC = matrix[j]; if (j < 2) {
             for (int n = 0; n < 48; n++)
                m.ForwardQuantizerMatrix[n] = q->ScalingList4x4[j * 3 + n / 16][n % 16];
          } else {
             for (int n = 0; n < 64; n++)
                m.ForwardQuantizerMatrix[n] = q->ScalingList8x8[j - 2][n];
          });
   EMIT(
       MFX_AVC_DIRECTMODE_STATE, d,
       for (unsigned n = 0; n < refs; n++) {
          d.DirectMVBufferAddress[n] = mv_addr(s, ref[n].picture_id);
          d.POCList[2 * n] = ref[n].TopFieldOrderCnt;
          d.POCList[2 * n + 1] = ref[n].BottomFieldOrderCnt;
       } d.DirectMVBufferWriteAddress = mv_addr(s, s->target);
       d.DirectMVBufferWriteAttributes = d.DirectMVBufferAttributes = sysmem;
       d.POCList[32] = p->CurrPic.TopFieldOrderCnt; d.POCList[33] = p->CurrPic.BottomFieldOrderCnt);
   for (unsigned n = 0; n < s->ns; n++) {
      if (n + 1 < s->ns)
         EMIT(MFD_AVC_SLICEADDR, a, a.IndirectBSDDataLength = len[n + 1];
              a.IndirectBSDDataStartAddress = start[n + 1]);
      EMIT(MFD_AVC_BSD_OBJECT, b, b.IndirectBSDDataLength = len[n];
           b.IndirectBSDDataStartAddress = start[n]; b.InlineData.LastSlice = n + 1 == s->ns;
           b.InlineData.FixPrevMBSkipped = 1; b.InlineData.IntraPredictionErrorControl = 1;
           b.InlineData.Intra8x84x4PredictionErrorConcealmentControl = 1;
           b.InlineData.ISliceConcealmentMode = 1);
   }
   return dw - storage;
}
