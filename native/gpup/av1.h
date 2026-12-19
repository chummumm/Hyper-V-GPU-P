// SPDX-License-Identifier: MIT
// AVP decode. See Mesa anv_video.c and genX_cmd_video.c.
#pragma once
#include <intel/vulkan/av1_tables.h>
enum { AV1_LINE = 4 * UNIT, AV1_LINES = 34, AV1_AUX = AV1_LINES * AV1_LINE + (MAX_SURFACES + 4) * UNIT };

static void av1_entries(uint16_t *dst, const struct syntax_element_cdf_table_layout *entries,
                        unsigned count) {
   for (unsigned i = 0; i < count; i++) {
      const struct syntax_element_cdf_table_layout *entry = &entries[i];
      unsigned pitch = entry->entry_count_per_cl;
      for (unsigned j = 0; j < entry->entry_count_total; j++) {
         size_t offset = 32 * (entry->start_cl + j / pitch) + j % pitch;
         assert(offset * 2 < av1_cdf_max_num_bytes && offset * 2 < UNIT);
         dst[offset] = entry->init_data[j];
      }
   }
}
static void av1_init_cdf(uintptr_t base) {
   for (unsigned i = 0; i < 4; i++) {
      uint16_t *dst = (void *)(base + UNIT * i);
#define FILL(name) av1_entries(dst, av1_cdf_##name, sizeof av1_cdf_##name / sizeof av1_cdf_##name[0])
      FILL(intra_part1);
      switch (i) {
      case 0: FILL(intra_coeffs_0); break;
      case 1: FILL(intra_coeffs_1); break;
      case 2: FILL(intra_coeffs_2); break;
      case 3: FILL(intra_coeffs_3); break;
      }
      FILL(intra_part2);
      FILL(inter);
#undef FILL
   }
}

static void av1_external_lines(struct GENX(AVP_PIPE_BUF_ADDR_STATE) *buf, uintptr_t scratch,
                               struct GENX(MEMORYADDRESSATTRIBUTES) sys) {
#define LINE(field, num) buf->field##Address = scratch + AV1_LINE*(num); buf->field##AddressAttributes = sys
   LINE(BitstreamLineRowstoreBuffer, 0);
   LINE(BitstreamTileLineRowstoreBuffer, 1);
   LINE(IntraPredictionLineRowstoreBuffer, 2);
   LINE(IntraPredictionTileLineRowstoreBuffer, 3);
   LINE(SpatialMotionVectorLineBuffer, 4);
   LINE(SpatialMotionVectorTileLineBuffer, 5);
   LINE(LoopRestorationMetaTileColumnBuffer, 6);
   LINE(LoopRestorationFilterTileLineYBuffer, 7);
   LINE(LoopRestorationFilterTileLineUBuffer, 8);
   LINE(LoopRestorationFilterTileLineVBuffer, 9);
   LINE(DeblockerFilterLineYBuffer, 10);
   LINE(DeblockerFilterLineUBuffer, 11);
   LINE(DeblockerFilterLineVBuffer, 12);
   LINE(DeblockerFilterTileLineYBuffer, 13);
   LINE(DeblockerFilterTileLineUBuffer, 14);
   LINE(DeblockerFilterTileLineVBuffer, 15);
   LINE(DeblockerFilterTileColumnYBuffer, 16);
   LINE(DeblockerFilterTileColumnUBuffer, 17);
   LINE(DeblockerFilterTileColumnVBuffer, 18);
   LINE(CDEFFilterLineBuffer, 19);
   LINE(CDEFFilterTileLineBuffer, 20);
   LINE(CDEFFilterTileColumnBuffer, 21);
   LINE(CDEFFilterMetaTileLineBuffer, 22);
   LINE(CDEFFilterMetaTileColumnBuffer, 23);
   LINE(CDEFFilterTopLeftCornerBuffer, 24);
   LINE(SuperResTileColumnYBuffer, 25);
   LINE(SuperResTileColumnUBuffer, 26);
   LINE(SuperResTileColumnVBuffer, 27);
   LINE(LoopRestorationFilterTileColumnYBuffer, 28);
   LINE(LoopRestorationFilterTileColumnUBuffer, 29);
   LINE(LoopRestorationFilterTileColumnVBuffer, 30);
   LINE(DecodedFrameStatusErrorBuffer, 31);
   LINE(DecodedBlockDataStreamoutBuffer, 32);
#if GFX_VER >= 20
   LINE(LoopRestorationFilterTileColumnAlignmentReadWriteBuffer, 33);
   buf->FilmGrainInjectedOutputFrameBufferAddressAttributes = sys;
   buf->FilmGrainSampleTemplateAddressAttributes = sys;
   buf->FilmGrainTileColumnDataReadWriteBufferAddressAttributes = sys;
#endif
#undef LINE
}

static unsigned av1_decode(struct session *s, const VADecPictureParameterBufferAV1 *p,
                           const VASliceParameterBufferAV1 *sl) {
   const __typeof__(p->pic_info_fields.bits) f = p->pic_info_fields.bits;
   const __typeof__(p->seq_info_fields.fields) seq = p->seq_info_fields.fields;
   const __typeof__(p->mode_control_fields.bits) mode = p->mode_control_fields.bits;
   const __typeof__(p->loop_restoration_fields.bits) lr = p->loop_restoration_fields.bits;
   const __typeof__(p->loop_filter_info_fields.bits) lf = p->loop_filter_info_fields.bits;
   const __typeof__(p->qmatrix_fields.bits) qm = p->qmatrix_fields.bits;
   const struct buffer *data = &s->b[s->input[0]];
   unsigned w = p->frame_width_minus1+1u, h = p->frame_height_minus1+1u;
   bool intra = !(f.frame_type & 1);
   if (p->current_frame != s->target || p->profile || p->bit_depth_idx != s->tenbit ||
       !seq.subsampling_x || !seq.subsampling_y || seq.mono_chrome || f.use_superres ||
       f.allow_intrabc || f.large_scale_tile || p->film_grain_info.film_grain_info_fields.bits.apply_grain ||
       (s->frame_width && (w != s->frame_width || h != s->frame_height)) ||
       w > s->width || h > s->height || s->width-w >= 16 || s->height-h >= 16 ||
       p->seg_info.segment_info_fields.bits.enabled || p->primary_ref_frame > 7 ||
       (intra && p->primary_ref_frame != 7) || p->order_hint_bits_minus_1 > 7 ||
       s->ns != 1 || p->tile_cols != 1 || p->tile_rows != 1 || sl->tile_row || sl->tile_column ||
       !data->data || !sl->slice_data_size || sl->slice_data_flag != VA_SLICE_DATA_FLAG_ALL ||
       sl->slice_data_offset > data->bytes || sl->slice_data_size > data->bytes - sl->slice_data_offset ||
       sl->slice_data_size > POOL-INPUT-4096)
      return 0;

   uint8_t ids[8] = {s->target};
   struct av1_ref *cur = s->av1 + s->target;
   *cur = (struct av1_ref){.hint = p->order_hint, .inter = !intra};
   unsigned signs = 0, sides = 0, active = 0;
   int previous = 0, second = 0, future = 0, dist[8] = {0};
   for (int i = 1; !intra && i <= 7; i++) {
      unsigned index = p->ref_frame_idx[i-1];
      if (index > 7 || (unsigned)p->wm[i-1].wmtype > 3)
         return 0;
      unsigned id = p->ref_frame_map[index];
      if (!decode_reference(s,id))
         return 0;
      ids[i] = id;
      cur->saved[i-1] = s->av1[id].hint;
      if (!seq.enable_order_hint)
         continue;
      int m = 1 << p->order_hint_bits_minus_1;
      int delta = cur->saved[i-1] - cur->hint;
      dist[i] = (delta & (m-1)) - (delta & m);
      if (dist[i] > 0) signs |= 1u << i;
      if (dist[i] >= 0) sides |= 1u << i;
      if (dist[i] > 0 && (!future || dist[i] < dist[future])) future = i;
      if (dist[i] < 0 && (!previous || dist[i] > dist[previous])) previous = i;
   }
   for (int i = 1; i <= 7; i++)
      if (dist[i] < dist[previous] && (!second || dist[i] > dist[second])) second = i;
   if (future) second = future;
   if (mode.skip_mode_present && (!previous || !second)) return 0;
   if (!intra && f.use_ref_frame_mvs) {
      bool last = s->av1[ids[1]].inter && s->av1[ids[1]].saved[6] != cur->saved[3];
      unsigned remaining = 2;
      if (last) active = 1;
      for (unsigned i = 5; i <= 7 && remaining; i++)
         if (dist[i] > 0 && s->av1[ids[i]].inter) {
            active |= 1u << (i-1);
            remaining--;
         }
      if (remaining && s->av1[ids[2]].inter) active |= 2;
   }

   uintptr_t base = (uintptr_t)s->gpu.mem, scratch = base + s->gpu.span - AV1_AUX;
   uintptr_t cdf = scratch + AV1_LINES * AV1_LINE;
   if (!s->gpu.done) av1_init_cdf(cdf);
   unsigned q = p->base_qindex;
   unsigned table = p->primary_ref_frame == 7 ? (q <= 20 ? 0 : q <= 60 ? 1 : q <= 120 ? 2 : 3) :
                    3 + ids[p->primary_ref_frame + 1];
   uintptr_t init = cdf + table * UNIT, update = cdf + (3 + s->target) * UNIT;
   if (f.disable_frame_end_update_cdf)
      memcpy((void *)update, (void *)init, av1_cdf_max_num_bytes);
   memcpy(s->gpu.mem+INPUT, data->data + sl->slice_data_offset, sl->slice_data_size);
   memset(s->gpu.mem+INPUT+sl->slice_data_size, 0, 4096);

   uint32_t *storage = (void *)s->gpu.mem, *dw = storage;
   struct bounds bounds = {base, s->gpu.span, s->frames, 0};
   struct GENX(MEMORYADDRESSATTRIBUTES) sys = {.MOCS = MEDIA_MOCS};
   struct GENX(MEMORYADDRESSATTRIBUTES) tile = {.MOCS = MEDIA_MOCS, .TiledResourceMode = MEDIA_TILE_MODE};
   for (unsigned i = 0; i < 2; i++)
      EMIT(MI_FORCE_WAKEUP, wake, wake.HEVCPowerWellControl = true; wake.MaskBits = 768);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate = 1);
   EMIT(AVP_VD_CONTROL_STATE, vd, vd.VDControlState.PipelineInitialization = true);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag = 1);
   EMIT(AVP_PIPE_MODE_SELECT, sel, sel.CodecSelect = Decode; sel.MultiEngineMode = SingleEngineMode);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag = 1);
   for (unsigned i = 0; i < (intra ? 1u : 9u); i++)
      EMIT(AVP_SURFACE_STATE, ss,
           ss.SurfaceID = i ? i + 5 : 0;
           ss.SurfaceFormat = s->tenbit ? AVP_P010 : AVP_PLANAR_420_8;
           ss.SurfacePitchMinus1 = s->pitch - 1;
           ss.YOffsetforUCb = s->uv);
   EMIT(AVP_PIPE_BUF_ADDR_STATE, buf,
        buf.DecodedOutputFrameBufferAddress = surf_addr(s, s->target);
        buf.DecodedOutputFrameBufferAddressAttributes = tile;
        buf.IntraBCDecodedOutputFrameBufferAddressAttributes = tile;
        buf.CurrentFrameMVWriteBufferAddress = mv_addr(s, s->target);
        buf.CurrentFrameMVWriteBufferAddressAttributes = sys;
        buf.ReferencePictureAttributes = tile;
        buf.CollocatedMVTemporalBufferAttributes = sys;
        for (unsigned i = 0; !intra && i < 8; i++) {
           buf.ReferencePictureAddress[i] = surf_addr(s, ids[i]);
           buf.CollocatedMVTemporalBufferAddress[i] = mv_addr(s, ids[i]);
        }
        buf.CDFTablesInitializationBufferAddress = init;
        buf.CDFTablesInitializationBufferAddressAttributes = sys;
        if (!f.disable_frame_end_update_cdf) buf.CDFTablesBackwardAdaptationBufferAddress = update;
        buf.CDFTablesBackwardAdaptationBufferAddressAttributes = sys;
        buf.AV1SegmentIDReadBufferAddressAttributes = sys;
        buf.AV1SegmentIDWriteBufferAddressAttributes = sys;
        av1_external_lines(&buf,scratch,sys);
#if GFX_VERx10 >= 125
        buf.OriginalUncompressedPictureSourceBufferAddressAttributes = sys;
        buf.DownscaledUncompressedPictureSourceBufferAddressAttributes = sys;
        buf.TileSizeStreamoutBufferAddressAttributes = sys;
        buf.TileStatisticsStreamoutBufferAddressAttributes = sys;
        buf.CUStreamoutBufferAddressAttributes = sys;
        buf.SSELineReadWriteBufferAddressAttributes = sys;
        buf.SSETileLineReadWriteBufferAddressAttributes = sys;
        buf.PostCDEFPixelsBufferAddressAttributes = sys;
#endif
        );
   EMIT(AVP_IND_OBJ_BASE_ADDR_STATE, ind,
        ind.AVPIndirectBitstreamObjectBaseAddress = base + INPUT;
        ind.AVPIndirectBitstreamObjectAddressAttributes = sys;
#if GFX_VERx10 >= 125
        ind.AVPIndirectCUObjectMemoryAddressAttributes = sys;
#endif
        );
   bool lossless = !q && !p->y_dc_delta_q && !p->u_dc_delta_q && !p->u_ac_delta_q &&
                   !p->v_dc_delta_q && !p->v_ac_delta_q;
   bool chroma = lr.cbframe_restoration_type || lr.crframe_restoration_type;
   bool restoration = lr.yframe_restoration_type || chroma;
#define REF(name) pic.name##FrameWidthinPixelMinus1 = w-1; pic.name##FrameHeightinPixelMinus1 = h-1; \
   pic.VerticalScaleFactorFor##name = pic.HorizontalScaleFactorFor##name = 1 << 14
   EMIT(AVP_PIC_STATE, pic,
        pic.FrameWidth = w-1;
        pic.FrameHeight = h-1;
        pic.SequencePixelBitDepthIdc = s->tenbit ? SeqPix_10bit : SeqPix_8bit;
        pic.SequenceChromaSubSamplingFormat = SS_420;
        pic.SequenceSuperblockSizeUsed = seq.use_128x128_superblock;
        pic.SequenceEnableOrderHintFlag = seq.enable_order_hint;
        pic.SequenceOrderHintBitsMinus1 = seq.enable_order_hint ? p->order_hint_bits_minus_1 : 0;
        pic.SequenceEnableFilterIntraFlag = seq.enable_filter_intra;
        pic.SequenceEnableIntraEdgeFilterFlag = seq.enable_intra_edge_filter;
        pic.SequenceEnableDualFilterFlag = seq.enable_dual_filter;
        pic.SequenceEnableInterIntraCompoundFlag = seq.enable_interintra_compound;
        pic.SequenceEnableMaskedCompoundFlag = seq.enable_masked_compound;
        pic.SequenceEnableJointCompoundFlag = seq.enable_jnt_comp;
        pic.AllowScreenContentToolsFlag = f.allow_screen_content_tools;
        pic.ForceIntegerMVFlag = f.force_integer_mv;
        pic.AllowWarpedMotionFlag = f.allow_warped_motion;
        pic.UseCDEFFilterFlag = !lossless && seq.enable_cdef;
        pic.FrameLevelLoopRestorationFilterEnable = restoration;
        pic.FrameType = f.frame_type;
        pic.IntraOnlyFlag = intra;
        pic.ErrorResilientModeFlag = f.error_resilient_mode;
        pic.PrimaryReferenceFrameIdx = p->primary_ref_frame;
        pic.DeltaQPresentFlag = mode.delta_q_present_flag;
        pic.DeltaQRes = mode.log2_delta_q_res;
        pic.FrameCodedLosslessMode = lossless;
        pic.BaseQindex = q;
        pic.YdcdeltaQ = p->y_dc_delta_q;
        pic.UdcdeltaQ = p->u_dc_delta_q;
        pic.UacdeltaQ = p->u_ac_delta_q;
        pic.VdcdeltaQ = p->v_dc_delta_q;
        pic.VacdeltaQ = p->v_ac_delta_q;
        pic.AllowHighPrecisionMV = f.allow_high_precision_mv;
        pic.FrameLevelReferenceModeSelect = mode.reference_select;
        pic.McompFilterType = p->interp_filter;
        pic.MotionModeSwitchableFlag = f.is_motion_mode_switchable;
        pic.UseReferenceFrameMVSetFlag = f.use_ref_frame_mvs;
        pic.ReferenceFrameSignBias = signs;
        pic.ReferenceFrameSide = sides;
        pic.CurrentFrameOrderHint = p->order_hint;
        pic.ReducedTxSetUsed = mode.reduced_tx_set_used;
        pic.FrameTransformMode = mode.tx_mode;
        pic.SkipModePresentFlag = mode.skip_mode_present;
        if (mode.skip_mode_present) {
           pic.SkipModeFrame0 = previous < second ? previous : second;
           pic.SkipModeFrame1 = previous < second ? second : previous;
        }
        pic.ReferenceFrameIdx1 = 1; pic.ReferenceFrameIdx2 = 2;
        pic.ReferenceFrameIdx3 = 3; pic.ReferenceFrameIdx4 = 4;
        pic.ReferenceFrameIdx5 = 5; pic.ReferenceFrameIdx6 = 6; pic.ReferenceFrameIdx7 = 7;
        if (!intra) {
           pic.GlobalMotionType1 = p->wm[0].wmtype;
           pic.GlobalMotionType2 = p->wm[1].wmtype;
           pic.GlobalMotionType3 = p->wm[2].wmtype;
           pic.GlobalMotionType4 = p->wm[3].wmtype;
           pic.GlobalMotionType5 = p->wm[4].wmtype;
           pic.GlobalMotionType6 = p->wm[5].wmtype;
           pic.GlobalMotionType7 = p->wm[6].wmtype;
           for (unsigned i = 0; i < 7; i++) {
              unsigned type = p->wm[i].wmtype;
              if (!type) continue;
              const int32_t *m = p->wm[i].wmmat;
              unsigned shift = type == 1 ? 13 + !f.allow_high_precision_mv : 10;
              uint32_t *a = pic.WarpParameters + 6*i;
              a[0] = (uint16_t)(m[0] >> shift);
              a[1] = (uint16_t)(m[1] >> shift);
              if (type >= 2) {
                 a[2] = (uint16_t)(((int64_t)m[2]-65536)>>1);
                 a[3] = (uint16_t)(m[3]>>1);
                 a[4] = type == 3 ? (uint16_t)(m[4]>>1) : (uint16_t)(-a[3]);
                 a[5] = type == 3 ? (uint16_t)(((int64_t)m[5]-65536)>>1) : a[2];
              }
           }
           REF(Intra); REF(Last); REF(Last2); REF(Last3); REF(Golden); REF(BWDREF); REF(ALTREF2); REF(ALTREF);
           for (unsigned i = 0; i < 8; i++) pic.ReferenceFrameOrderHint[i] = s->av1[ids[i]].hint;
        });
#undef REF
#define SAVED(i) inter.SavedOrderHints##i[j] = s->av1[ids[1+i]].saved[j]
   EMIT(AVP_INTER_PRED_STATE, inter,
        inter.ActiveReferenceBitmask = active;
        for (unsigned j = 0; !intra && j < 7; j++) {
           SAVED(0); SAVED(1); SAVED(2); SAVED(3); SAVED(4); SAVED(5); SAVED(6);
        });
#undef SAVED
   EMIT(AVP_SEGMENT_STATE, seg,
        seg.SegmentLosslessFlag = lossless;
        seg.SegmentLumaYQMLevel = qm.using_qmatrix && !lossless ? qm.qm_y : 15;
        seg.SegmentChromaUQMLevel = qm.using_qmatrix && !lossless ? qm.qm_u : 15;
        seg.SegmentChromaVQMLevel = qm.using_qmatrix && !lossless ? qm.qm_v : 15);
#define FILTER(i) fil.DeblockerFilterRefDeltas##i = p->ref_deltas[i]; \
   fil.CDEFYStrength##i = p->cdef_y_strengths[i]; fil.CDEFUVStrength##i = p->cdef_uv_strengths[i]
   EMIT(AVP_INLOOP_FILTER_STATE, fil,
        fil.LumaYDeblockerFilterLevelVertical = p->filter_level[0];
        fil.LumaYDeblockerFilterLevelHorizontal = p->filter_level[1];
        fil.ChromaUDeblockerFilterLevel = p->filter_level_u;
        fil.ChromaVDeblockerFilterLevel = p->filter_level_v;
        fil.DeblockerFilterSharpnessLevel = lf.sharpness_level;
        fil.DeblockerFilterModeRefDeltaEnableFlag = lf.mode_ref_delta_enabled;
        fil.DeblockerDeltaLFResolution = mode.log2_delta_lf_res;
        fil.DeblockerFilterDeltaLFMultiFlag = mode.delta_lf_multi;
        fil.DeblockerFilterDeltaLFPresentFlag = mode.delta_lf_present_flag;
        fil.DeblockerFilterModeDeltas0 = p->mode_deltas[0];
        fil.DeblockerFilterModeDeltas1 = p->mode_deltas[1];
        FILTER(0); FILTER(1); FILTER(2); FILTER(3); FILTER(4); FILTER(5); FILTER(6); FILTER(7);
        fil.CDEFBits = p->cdef_bits;
        fil.CDEFFilterDmpaingFactorMinus3 = p->cdef_damping_minus_3;
        fil.SuperResUpscaledFrameWidthMinus1 = w-1;
        fil.SuperResDenom = 8;
        fil.FrameLoopRestorationFilterLumaY = lr.yframe_restoration_type;
        fil.FrameLoopRestorationFilterChromaU = lr.cbframe_restoration_type;
        fil.FrameLoopRestorationFilterChromaV = lr.crframe_restoration_type;
        fil.LoopRestorationUnitSizeLumaY = restoration ? lr.lr_unit_shift : 0;
        fil.UseSameLoopRestorationUnitSizeChromasUVFlag = chroma && !lr.lr_uv_shift);
#undef FILTER
   unsigned sb = seq.use_128x128_superblock ? 128 : 64;
   EMIT(AVP_TILE_CODING, til,
        til.TileWidthinSBMinus1 = (w-1)/sb;
        til.TileHeightinSBMinus1 = (h-1)/sb;
        til.IsLastTileofRowFlag = til.IsLastTileofColumnFlag = true;
        til.IsStartTileofTileGroupFlag = til.IsEndTileofTileGroupFlag = true;
        til.IsLastTileofFrameFlag = true;
        til.DisableCDFUpdateFlag = f.disable_cdf_update;
        til.DisableFrameContextUpdateFlag = f.disable_frame_end_update_cdf;
        til.NumberofActiveBEPipes = 1);
   EMIT(AVP_BSD_OBJECT, bsd, bsd.TileIndirectBSDDataLength = sl->slice_data_size);
   EMIT(AVP_VD_CONTROL_STATE, vd, vd.VDControlState.MemoryImplicitFlush = 1);
   EMIT(VD_PIPELINE_FLUSH, flush,
        flush.AVPPipelineDone = flush.AVPPipelineCommandFlush = flush.VDCommandMessageParserDone = true);
   return dw-storage;
}
