// SPDX-License-Identifier: MIT
// GFX125 HCP VP9. Probability layout from Mesa's anv_video.c, vp9_tables.h.
#pragma once
#include <intel/vulkan/vp9_tables.h>
#include <stddef.h>
enum { VP9_MV = 20 * UNIT, VP9_AUX = HCP_AUX + 4 * UNIT + 2 * VP9_MV };
_Static_assert(sizeof(vp9_frame_context) == 2048, "unexpected probability table size");
_Static_assert(offsetof(vp9_frame_context, inter_mode_probs) == 1667, "bad VP9 inter offset");
_Static_assert(offsetof(vp9_frame_context, seg_tree_probs) == 2010, "bad VP9 segment offset");

static vp9_frame_context *vp9_context(struct session *s, unsigned index) {
   return (void *)(s->gpu.mem + s->gpu.span - VP9_AUX + HCP_AUX + index * UNIT);
}

static void vp9_defaults(vp9_frame_context *ctx, bool key) {
   *ctx = (vp9_frame_context){.tx_probs = default_tx_probs};
#define COPY(name) memcpy(ctx->name, default_##name, sizeof ctx->name)
   COPY(coef_probs_4x4);
   COPY(coef_probs_8x8);
   COPY(coef_probs_16x16);
   COPY(coef_probs_32x32);
   COPY(skip_probs);
   COPY(seg_tree_probs);
   COPY(seg_pred_probs);
   if (key) {
      memcpy(ctx->partition_probs, vp9_kf_partition_probs, sizeof ctx->partition_probs);
      memcpy(ctx->uv_mode_probs, vp9_kf_uv_mode_probs, sizeof ctx->uv_mode_probs);
   } else {
      COPY(inter_mode_probs);
      COPY(switchable_interp_prob);
      COPY(intra_inter_prob);
      COPY(comp_inter_prob);
      COPY(single_ref_prob);
      COPY(comp_ref_prob);
      COPY(y_mode_prob);
      COPY(partition_probs);
      COPY(uv_mode_probs);
      ctx->nmvc = default_nmv_context;
   }
#undef COPY
}

// The first inter frame after a key needs the adapted coefficient and skip
// probabilities but the default inter-mode section. Only update after the fence.
static void vp9_finish(struct session *s, const VADecPictureParameterBufferVP9 *p) {
   if (!p->pic_fields.bits.frame_type) {
      vp9_frame_context inter;
      vp9_defaults(&inter, false);
      size_t start = offsetof(vp9_frame_context, inter_mode_probs);
      memcpy((uint8_t *)vp9_context(s, 0) + start, (uint8_t *)&inter + start,
             offsetof(vp9_frame_context, seg_tree_probs) - start);
   }
   s->vp9.inter = p->pic_fields.bits.frame_type;
   s->vp9.shown = p->pic_fields.bits.show_frame;
   s->vp9.parity ^= 1;
}

static unsigned vp9_decode(struct session *s, const VADecPictureParameterBufferVP9 *p,
                           const VASliceParameterBufferVP9 *sl) {
   const __typeof__(p->pic_fields.bits) f = p->pic_fields.bits;
   const struct buffer *data = &s->b[s->input[0]];
   unsigned w = p->frame_width, h = p->frame_height, header = p->frame_header_length_in_bytes;
   bool key = !f.frame_type;
   if (!w || !h || (s->frame_width && (w != s->frame_width || h != s->frame_height)) ||
       w > s->width || h > s->height || s->width-w >= 16 || s->height-h >= 16 ||
       !f.subsampling_x || !f.subsampling_y || f.intra_only || (!s->gpu.done && !key) ||
       p->profile != (s->tenbit ? 2 : 0) || p->bit_depth != (s->tenbit ? 10 : 8) ||
       p->log2_tile_columns > 6 || p->log2_tile_rows > 2 || f.mcomp_filter_type > 4 ||
       s->ns != 1 || !data->data || data->bytes > POOL-INPUT-4096 ||
       sl->slice_data_flag != VA_SLICE_DATA_FLAG_ALL || sl->slice_data_offset ||
       sl->slice_data_size != data->bytes || !header || !p->first_partition_size ||
       header + p->first_partition_size >= data->bytes)
      return 0;
   const unsigned indices[] = { f.last_ref_frame, f.golden_ref_frame, f.alt_ref_frame };
   uint8_t ids[3] = {0};
   for (unsigned i = 0; !key && i < 3; i++) {
      unsigned id = p->reference_frames[indices[i]];
      if (!id || id > MAX_SURFACES || id == s->target || !s->valid[id])
         return 0;
      ids[i] = id;
   }
   uintptr_t base = (uintptr_t)s->gpu.mem, scratch = base + s->gpu.span - VP9_AUX;
   uintptr_t mv = base + s->gpu.span - 2 * VP9_MV;
   if (key || f.error_resilient_mode) {
      memset((void *)(scratch + 8 * HCP_SCRATCH), 0, HCP_SCRATCH);
      memset((void *)mv, 0, 2 * VP9_MV);
      for (unsigned i = 0; i < 4; i++)
         vp9_defaults(vp9_context(s, i), key && !i);
   }
   vp9_frame_context *prob = vp9_context(s, key || f.error_resilient_mode ? 0 : f.frame_context_idx);
   if (f.segmentation_enabled && f.segmentation_update_map) {
      for (unsigned i = 0; i < 4; i++) {
         vp9_frame_context *ctx = vp9_context(s, i);
         memcpy(ctx->seg_tree_probs, p->mb_segment_tree_probs, sizeof ctx->seg_tree_probs);
         memcpy(ctx->seg_pred_probs, p->segment_pred_probs, sizeof ctx->seg_pred_probs);
      }
   }
   memcpy(s->gpu.mem + INPUT, data->data, data->bytes);
   memset(s->gpu.mem + INPUT + data->bytes, 0, 4096);
   uint32_t *storage = (void *)s->gpu.mem;
   struct bounds bounds = {base, s->gpu.span, s->frames, 0};
   uint32_t *dw = storage + hcp_setup(s, ids, key ? 0 : 3, scratch, (uintptr_t)prob,
                                      mv + s->vp9.parity * VP9_MV, mv + (!s->vp9.parity) * VP9_MV);
   for (unsigned i = 0; i < (f.segmentation_enabled ? 8u : 1u); i++) {
      const VASegmentParameterVP9 *q = &sl->seg_param[i];
#define FILTER(n) seg.FilterLevelRef##n##Mode0 = q->filter_level[n][0]; seg.FilterLevelRef##n##Mode1 = q->filter_level[n][1]
      EMIT(HCP_VP9_SEGMENT_STATE, seg,
           seg.SegmentID = i;
           seg.SegmentSkipped = q->segment_flags.fields.segment_reference_skipped;
           seg.SegmentReferenceEnable = q->segment_flags.fields.segment_reference_enabled;
           seg.SegmentReference = q->segment_flags.fields.segment_reference;
           seg.LumaDCQuantScale = q->luma_dc_quant_scale;
           seg.LumaACQuantScale = q->luma_ac_quant_scale;
           seg.ChromaDCQuantScale = q->chroma_dc_quant_scale;
           seg.ChromaACQuantScale = q->chroma_ac_quant_scale;
           FILTER(0); FILTER(1); FILTER(2); FILTER(3));
#undef FILTER
   }
   EMIT(HCP_VP9_PIC_STATE, pic,
        pic.FrameWidth = ((w+7)&~7u)-1;
        pic.FrameHeight = ((h+7)&~7u)-1;
        pic.FrameType = f.frame_type;
        pic.AdaptProbabilities = !f.error_resilient_mode && !f.frame_parallel_decoding_mode;
        pic.RefreshFrameContextEnable = f.refresh_frame_context;
        pic.ErrorResilientModeEnable = f.error_resilient_mode;
        pic.FrameParallelDecodingModeEnable = f.frame_parallel_decoding_mode;
        pic.FilterLevel = p->filter_level;
        pic.SharpnessLevel = p->sharpness_level;
        pic.LosslessMode = f.lossless_flag;
        pic.SegmentationEnable = f.segmentation_enabled;
        pic.SegmentationUpdateMap = f.segmentation_enabled && f.segmentation_update_map;
        pic.SegmentIDStreamOutEnable = pic.SegmentationUpdateMap;
        pic.SegmentIDStreamInEnable = key || f.error_resilient_mode ||
           (f.segmentation_enabled && (!f.segmentation_update_map || f.segmentation_temporal_update));
        pic.Log2TileColumn = p->log2_tile_columns;
        pic.Log2TileRow = p->log2_tile_rows;
        pic.ChromaSamplingFormat = Format_420;
        pic.BitDepth = s->tenbit ? _10bit : _8bit;
        pic.ProfileLevel = p->profile;
        pic.UncompressedHeaderLength = header;
        pic.FirstPartitionSize = p->first_partition_size;
        pic.MotionCompScalingEnable = true;
        if (!key) {
           pic.AllowHiPrecisionMV = f.allow_high_precision_mv;
           pic.MotionCompensationFilterType = f.mcomp_filter_type;
           pic.SegmentationTemporalUpdate = pic.SegmentationUpdateMap && f.segmentation_temporal_update;
           pic.ReferenceFrameSignBias = f.last_ref_frame_sign_bias | f.golden_ref_frame_sign_bias << 1 |
                                        f.alt_ref_frame_sign_bias << 2;
           pic.LastFrameType = s->vp9.inter;
           pic.UsePrevinFindMVReferences = s->vp9.inter && s->vp9.shown && !f.error_resilient_mode;
           pic.HorizontalScaleFactorforLAST = pic.VerticalScaleFactorforLAST = 1 << 14;
           pic.HorizontalScaleFactorforGOLDEN = pic.VerticalScaleFactorforGOLDEN = 1 << 14;
           pic.HorizontalScaleFactorforALTREF = pic.VerticalScaleFactorforALTREF = 1 << 14;
           pic.LastFrameWidth = pic.GoldenFrameWidth = pic.AltrefFrameWidth = w-1;
           pic.LastFrameHeight = pic.GoldenFrameHeight = pic.AltrefFrameHeight = h-1;
        });
   EMIT(HCP_BSD_OBJECT, bsd, bsd.IndirectBSDDataLength = data->bytes-header;
        bsd.IndirectBSDDataStartAddress = header);
   EMIT(VD_CONTROL_STATE, cs, cs.MemoryImplicitFlush = true);
   EMIT(VD_PIPELINE_FLUSH, flush,
        flush.HEVCPipelineDone = flush.HEVCPipelineCommandFlush = flush.VDCommandMessageParserDone = true);
   return dw-storage;
}
