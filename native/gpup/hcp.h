// SPDX-License-Identifier: MIT
// GFX125 HCP long-format decode. The client supplies parsed VA slices.
// See Mesa genX_cmd_video.c (anv_h265_decode_video) for picture programming.
#pragma once
enum { HCP_SCRATCH = 4 * UNIT, HCP_AUX = 9 * HCP_SCRATCH };

static unsigned hcp_setup(struct session *s, const uint8_t *ids, unsigned refs,
                          uintptr_t scratch, uintptr_t prob, uintptr_t mv, uintptr_t prev) {
   bool vp9 = prob != 0;
   uintptr_t base = (uintptr_t)decode_batch(s);

   uint32_t *storage = (void *)decode_batch(s), *dw = storage;
   struct bounds bounds = {base, (s->gpu.span - s->dec.offset), s->frames, 0};
   struct GENX(MEMORYADDRESSATTRIBUTES) sys = {.MOCS = MEDIA_MOCS};
   struct GENX(MEMORYADDRESSATTRIBUTES) tile = {.MOCS = MEDIA_MOCS, .TiledResourceMode = MEDIA_TILE_MODE};
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate = 1);
   EMIT(MI_FORCE_WAKEUP, power, power.HEVCPowerWellControl = 1; power.MaskBits = 768);
   EMIT(VD_CONTROL_STATE, cs, cs.PipelineInitialization = true);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag = 1);
   EMIT(HCP_PIPE_MODE_SELECT, mode, mode.CodecSelect = Decode; mode.CodecStandardSelect = vp9 ? VP9 : HEVC);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag = 1);
   for (unsigned ref = 0; ref < (vp9 ? 1 + refs : 2); ref++) {
      EMIT(HCP_SURFACE_STATE, ss,
           ss.SurfacePitch = s->pitch - 1;
           ss.SurfaceID = vp9 ? (ref ? ref + 1 : 0) : (ref ? HCP_ReferencePicture : HCP_CurrentDecodedPicture);
           ss.SurfaceFormat = s->tenbit ? P010 : PLANAR_420_8;
           ss.YOffsetforUCb = s->uv;
           ss.DefaultAlphaValue = 0xffff);
   }
#define ROW_STORE(field, index) \
   buf.field##Address = scratch + HCP_SCRATCH * (index); buf.field##AddressAttributes = sys
   EMIT(HCP_PIPE_BUF_ADDR_STATE, buf,
        // Even unused address records require a valid cache policy.
        buf.OriginalUncompressedPictureSourceAddressAttributes = sys;
        buf.StreamOutDataDestinationAddressAttributes = sys;
        buf.DecodedPictureStatusBufferAddressAttributes = sys;
        buf.LCUILDBStreamOutBufferAddressAttributes = sys;
        buf.VP9ProbabilityBufferAddressAttributes = sys;
        buf.VP9SegmentIDBufferAddressAttributes = sys;
        buf.VP9HVDLineRowStoreBufferAddressAttributes = sys;
        buf.VP9HVDTileRowStoreBufferAddressAttributes = sys;
        buf.SAOStreamOutDataDestinationBufferAddressAttributes = sys;
        buf.FrameStatisticsStreamOutDataDestinationBufferAddressAttributes = sys;
        buf.SSESourcePixelRowStoreBufferAddressAttributes = sys;
        buf.HCPScalabilitySliceStateBufferAddressAttributes = sys;
        buf.HCPScalabilityCABACDecodedSyntaxElementsBufferAddressAttributes = sys;
        buf.MVUpperRightColumnStoreBufferAddressAttributes = sys;
        buf.IntraPredictionUpperRightColumnStoreBufferAddressAttributes = sys;
        buf.IntraPredictionLeftReconColumnStoreBufferAddressAttributes = sys;
        buf.DecodedPictureAddress = surf_addr(s, s->target);
        buf.DecodedPictureAddressAttributes = tile;
        ROW_STORE(DeblockingFilterLineBuffer, 0);
        ROW_STORE(DeblockingFilterTileLineBuffer, 1);
        ROW_STORE(DeblockingFilterTileColumnBuffer, 2);
        ROW_STORE(MetadataLineBuffer, 3);
        ROW_STORE(MetadataTileLineBuffer, 4);
        ROW_STORE(MetadataTileColumnBuffer, 5);
        if (vp9) {
           buf.SAOLineBufferAddressAttributes = sys;
           buf.SAOTileLineBufferAddressAttributes = sys;
           buf.SAOTileColumnBufferAddressAttributes = sys;
           ROW_STORE(VP9HVDLineRowStoreBuffer, 6);
           ROW_STORE(VP9HVDTileRowStoreBuffer, 7);
           ROW_STORE(VP9SegmentIDBuffer, 8);
           buf.VP9ProbabilityBufferAddress = prob;
           if (refs) {
              buf.CurrentMVTemporalBufferAddress = mv;
              buf.CollocatedMVTemporalBufferAddress[0] = prev;
           }
        } else {
           ROW_STORE(SAOLineBuffer, 6);
           ROW_STORE(SAOTileLineBuffer, 7);
           ROW_STORE(SAOTileColumnBuffer, 8);
           buf.CurrentMVTemporalBufferAddress = mv_addr(s, s->target);
        }
        buf.CurrentMVTemporalBufferAddressAttributes = sys;
        buf.ReferencePictureAddressAttributes = tile;
        buf.CollocatedMVTemporalBufferAddressAttributes = sys;
        for (unsigned i = 0; i < (vp9 ? refs : 8); i++) {
           unsigned id = i < refs ? ids[i] : (refs ? ids[0] : s->target);
           buf.ReferencePictureAddress[i] = surf_addr(s, id);
           if (!vp9) buf.CollocatedMVTemporalBufferAddress[i] = mv_addr(s, id);
        });
#undef ROW_STORE
   EMIT(HCP_IND_OBJ_BASE_ADDR_STATE, ind,
        // Even unused address records require a valid cache policy.
        ind.HCPIndirectCUObjectAddressAttributes = sys;
        ind.HCPPAKBSEObjectAddressAttributes = sys;
        ind.HCPVP9PAKCompressedHeaderSyntaxStreamInAddressAttributes = sys;
        ind.HCPVP9PAKProbabilityCounterStreamOutAddressAttributes = sys;
        ind.HCPVP9PAKProbabilityDeltasStreamInAddressAttributes = sys;
        ind.HCPVP9PAKTileRecordStreamOutAddressAttributes = sys;
        ind.HCPVP9PAKCULevelStatisticStreamOutAddressAttributes = sys;
        ind.HCPIndirectBitstreamObjectBaseAddress = base + INPUT;
        ind.HCPIndirectBitstreamObjectAddressAttributes = sys;
        ind.HCPIndirectBitstreamObjectAccessUpperBound = base + POOL);
   return dw - storage;
}

static unsigned hevc_decode(struct session *s, const VAPictureParameterBufferHEVC *p,
                            const VASliceParameterBufferHEVC *sl) {
   const __typeof__(p->pic_fields.bits) f = p->pic_fields.bits;
   const unsigned w = p->pic_width_in_luma_samples, h = p->pic_height_in_luma_samples;
   unsigned cu = p->log2_min_luma_coding_block_size_minus3;
   unsigned tu = p->log2_min_transform_block_size_minus2;
   // Progressive Main/Main10 with independent slices. VA supplies raster order scaling lists.
   const VAIQMatrixBufferHEVC *iq = f.scaling_list_enabled_flag ? (void *)s->b[s->iq].data : NULL;
   if (!w || !h || w > s->width || h > s->height || s->width-w >= 16 || s->height-h >= 16 ||
       p->CurrPic.picture_id != s->target || (p->CurrPic.flags & VA_PICTURE_HEVC_FIELD_PIC) ||
       f.chroma_format_idc != 1 || f.pcm_enabled_flag || (f.scaling_list_enabled_flag && !iq) ||
       f.tiles_enabled_flag || f.separate_colour_plane_flag ||
       p->bit_depth_luma_minus8 != (s->tenbit ? 2 : 0) ||
       p->bit_depth_chroma_minus8 != (s->tenbit ? 2 : 0) || cu + p->log2_diff_max_min_luma_coding_block_size > 3 ||
       tu + p->log2_diff_max_min_transform_block_size > 3 || (w | h) & ((8u << cu)-1) ||
       sl->slice_segment_address || sl->LongSliceFlags.fields.slice_type > 2)
      return 0;
   const unsigned ctb = 8u << (cu + p->log2_diff_max_min_luma_coding_block_size);
   const unsigned cols = (w + ctb - 1) / ctb, rows = (h + ctb - 1) / ctb;
   uint8_t slot[15], ids[8] = {0};
   memset(slot, 0xff, sizeof slot);
   unsigned lists = 2 - sl->LongSliceFlags.fields.slice_type, refs = 0, total = 0;
   const VASliceParameterBufferHEVC *params[MAX_SLICES] = {0};
   struct slice_info {
      unsigned offset, length, collocated;
      bool low_delay, weighted;
   } info[MAX_SLICES] = {0};

   // Allocate HCP reference slots across the whole picture. Validate every
   // segment before emitting any commands or exposing the target to readers.
   for (unsigned n = 0; n < s->ns; n++) {
      const struct buffer *data = &s->b[s->input[n]];
      params[n] = (void *)s->b[s->sl[n]].data;
      if (!params[n])
         return 0;
      sl = params[n];
      const __typeof__(sl->LongSliceFlags.fields) sf = sl->LongSliceFlags.fields;
      int qp = 26 + p->init_qp_minus26 + sl->slice_qp_delta;
      if (sf.LastSliceOfPic != (n + 1 == s->ns) || sf.dependent_slice_segment_flag ||
          sf.slice_type != 2 - lists || sl->slice_segment_address >= rows * cols ||
          (n && sl->slice_segment_address <= params[n - 1]->slice_segment_address) ||
          qp < -12 || qp > 51 || sl->five_minus_max_num_merge_cand > 4 ||
          sl->slice_data_flag != VA_SLICE_DATA_FLAG_ALL || !data->data || data->bytes < 3 ||
          data->bytes > POOL - INPUT - 4096 - total || sl->slice_data_size != data->bytes ||
          sl->slice_data_offset || sl->slice_data_byte_offset < 2 ||
          sl->slice_data_byte_offset >= data->bytes || sl->slice_data_byte_offset > UINT16_MAX ||
          (data->data[0] >> 1) > 21)
         return 0;
      unsigned count[2] = {sl->num_ref_idx_l0_active_minus1 + 1u, sl->num_ref_idx_l1_active_minus1 + 1u};
      bool low_delay = true;
      for (unsigned list = 0; list < lists; list++) {
         if (count[list] > 15)
            return 0;
         for (unsigned i = 0; i < count[list]; i++) {
            unsigned k = sl->RefPicList[list][i];
            if (k >= 15)
               return 0;
            const VAPictureHEVC *r = p->ReferenceFrames + k;
            if (r->flags & (VA_PICTURE_HEVC_INVALID | VA_PICTURE_HEVC_FIELD_PIC) ||
                !decode_reference(s,r->picture_id))
               return 0;
            if (slot[k] == 0xff) {
               if (refs == 8)
                  return 0;
               slot[k] = refs;
               ids[refs++] = r->picture_id;
            }
            if (r->pic_order_cnt > p->CurrPic.pic_order_cnt)
               low_delay = false;
         }
      }
      unsigned collocated = 0;
      bool weighted = (lists == 1 && f.weighted_pred_flag) || (lists == 2 && f.weighted_bipred_flag);
      int chroma_denom = sl->luma_log2_weight_denom + sl->delta_chroma_log2_weight_denom;
      if (weighted && (sl->luma_log2_weight_denom > 7 || chroma_denom < 0 || chroma_denom > 7))
         return 0;
      if (lists && sf.slice_temporal_mvp_enabled_flag) {
         unsigned list = sf.slice_type == 1 || sf.collocated_from_l0_flag ? 0 : 1;
         if (list >= lists || sl->collocated_ref_idx >= count[list])
            return 0;
         collocated = slot[sl->RefPicList[list][sl->collocated_ref_idx]];
      }
      info[n] = (struct slice_info){total, data->bytes, collocated, low_delay, weighted};
      memcpy(decode_batch(s) + INPUT + total, data->data, data->bytes);
      total += data->bytes;
   }
   memset(decode_batch(s) + INPUT + total, 0, 4096);
   uintptr_t base = (uintptr_t)decode_batch(s);
   uint32_t *storage = (void *)decode_batch(s);
   struct bounds bounds = {base, (s->gpu.span - s->dec.offset), s->frames, 0};
   uint32_t *dw = storage + hcp_setup(s, ids, refs, base + (s->gpu.span - s->dec.offset) - HCP_AUX, 0, 0, 0);
   for (unsigned size = 0; size < 4; size++)
      for (unsigned pred = 0; pred < 2; pred++)
         for (unsigned color = 0; color < (size == 3 ? 1u : 3u); color++) {
            unsigned idx = pred * 3 + color;
            const uint8_t *matrix = NULL;
            unsigned dc = size > 1 ? 16 : 0;
            if (iq) {
               switch (size) {
               case 0: matrix = iq->ScalingList4x4[idx]; break;
               case 1: matrix = iq->ScalingList8x8[idx]; break;
               case 2: matrix = iq->ScalingList16x16[idx]; dc = iq->ScalingListDC16x16[idx]; break;
               case 3: matrix = iq->ScalingList32x32[pred]; dc = iq->ScalingListDC32x32[pred]; break;
               }
            }
            EMIT(HCP_QM_STATE, qm, qm.SizeID = size; qm.PredictionType = pred;
                 qm.ColorComponent = color; qm.DCCoefficient = dc;
                 for (unsigned q = 0; q < (size ? 64u : 16u); q++)
                    qm.QuantizerMatrix8x8[q] = matrix ? matrix[q] : 16);
         }
   EMIT(HCP_PIC_STATE, pic,
        pic.FrameWidthInMinimumCodingBlockSize = (w >> (cu + 3)) - 1;
        pic.FrameHeightInMinimumCodingBlockSize = (h >> (cu + 3)) - 1;
        pic.MinCUSize = cu;
        pic.LCUSize = cu + p->log2_diff_max_min_luma_coding_block_size;
        pic.MinTUSize = tu;
        pic.MaxTUSize = tu + p->log2_diff_max_min_transform_block_size;
        pic.ChromaSubsampling = f.chroma_format_idc;
        pic.Log2MaxTransformSkipSize = 2;
        pic.SampleAdaptiveOffsetEnable = p->slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag;
        pic.CUQPDeltaEnable = f.cu_qp_delta_enabled_flag;
        pic.MaxDQPDepth = p->diff_cu_qp_delta_depth;
        pic.ConstrainedIntraPrediction = f.constrained_intra_pred_flag;
        pic.Log2ParallelMergeLevel = p->log2_parallel_merge_level_minus2;
        pic.SignDataHiding = f.sign_data_hiding_enabled_flag;
        pic.LoopFilterEnable = f.loop_filter_across_tiles_enabled_flag;
        pic.WeightedPredicationEnable = f.weighted_pred_flag;
        pic.WeightedBiPredicationEnable = f.weighted_bipred_flag;
        pic.EntropyCodingSyncEnable = f.entropy_coding_sync_enabled_flag;
        pic.TopField = true;
        pic.TransformSkipEnable = f.transform_skip_enabled_flag;
        pic.AMPEnable = f.amp_enabled_flag;
        pic.TransquantBypassEnable = f.transquant_bypass_enabled_flag;
        pic.StrongIntraSmoothingEnable = f.strong_intra_smoothing_enabled_flag;
        pic.PictureCbQPOffset = p->pps_cb_qp_offset;
        pic.PictureCrQPOffset = p->pps_cr_qp_offset;
        pic.IntraMaxTransformHierarchyDepth = p->max_transform_hierarchy_depth_intra;
        pic.InterMaxTransformHierarchyDepth = p->max_transform_hierarchy_depth_inter;
        pic.ChromaBitDepth = pic.LumaBitDepth = p->bit_depth_luma_minus8);
   for (unsigned n = 0; n < s->ns; n++) {
      sl = params[n];
      const __typeof__(sl->LongSliceFlags.fields) sf = sl->LongSliceFlags.fields;
      unsigned next = n + 1 < s->ns ? params[n+1]->slice_segment_address : 0;
      int qp = 26 + p->init_qp_minus26 + sl->slice_qp_delta;
      bool weighted = info[n].weighted;
      int chroma_denom = sl->luma_log2_weight_denom + sl->delta_chroma_log2_weight_denom;
      unsigned count[2] = {sl->num_ref_idx_l0_active_minus1 + 1u, sl->num_ref_idx_l1_active_minus1 + 1u};
      EMIT(HCP_SLICE_STATE, slice,
           slice.SliceType = sf.slice_type;
           slice.SliceHorizontalPosition = slice.OriginalSliceStartCtbX = sl->slice_segment_address % cols;
           slice.SliceVerticalPosition = slice.OriginalSliceStartCtbY = sl->slice_segment_address / cols;
           slice.NextSliceHorizontalPosition = next % cols;
           slice.NextSliceVerticalPosition = next / cols;
           slice.LastSlice = sf.LastSliceOfPic; slice.LastSliceofTile = sf.LastSliceOfPic;
           slice.SliceTemporalMVPEnable = lists && sf.slice_temporal_mvp_enabled_flag;
           slice.SliceQPSign = qp < 0;
           slice.SliceQP = abs(qp);
           slice.SliceCbQPOffset = sl->slice_cb_qp_offset;
           slice.SliceCrQPOffset = sl->slice_cr_qp_offset;
           slice.SliceHeaderDisableDeblockingFilter = sf.slice_deblocking_filter_disabled_flag;
           slice.SliceTCOffsetDiv2 = sl->slice_tc_offset_div2;
           slice.SliceBetaOffsetDiv2 = sl->slice_beta_offset_div2;
           slice.SliceLoopFilterEnable = sf.slice_loop_filter_across_slices_enabled_flag;
           slice.SliceSAOChroma = sf.slice_sao_chroma_flag;
           slice.SliceSAOLuma = sf.slice_sao_luma_flag;
           slice.MVDL1Zero = sf.mvd_l1_zero_flag;
           slice.LowDelay = info[n].low_delay;
           slice.CollocatedFromL0 = sf.collocated_from_l0_flag;
           slice.Log2WeightDenominatorLuma = weighted ? sl->luma_log2_weight_denom : 0;
           slice.Log2WeightDenominatorChroma = weighted ? chroma_denom : 0;
           slice.CABACInit = sf.cabac_init_flag;
           slice.MaxMergeIndex = 4 - sl->five_minus_max_num_merge_cand;
           slice.CollocatedMVTemporalBufferIndex = info[n].collocated;
           slice.SliceHeaderLength = sl->slice_data_byte_offset);
      for (unsigned list = 0; list < lists; list++) {
         EMIT(HCP_REF_IDX_STATE, ref,
              ref.ReferencePictureListSelect = list;
              ref.NumberofReferenceIndexesActive = count[list] - 1;
              for (unsigned i = 0; i < count[list]; i++) {
                 unsigned k = sl->RefPicList[list][i];
                 const VAPictureHEVC *r = &p->ReferenceFrames[k];
                 int64_t diff = (int64_t)p->CurrPic.pic_order_cnt - r->pic_order_cnt;
                 ref.ReferenceListEntry[i].ReferencePicturetbValue =
                    (uint8_t)(diff < -128 ? -128 : diff > 127 ? 127 : diff);
                 ref.ReferenceListEntry[i].ListEntry = slot[k];
                 ref.ReferenceListEntry[i].LongTermReference = !!(r->flags & VA_PICTURE_HEVC_LONG_TERM_REFERENCE);
                 ref.ReferenceListEntry[i].TopField = true;
              });
      }
      for (unsigned list = 0; weighted && list < lists; list++) {
         const int8_t *yw = list ? sl->delta_luma_weight_l1 : sl->delta_luma_weight_l0;
         const int8_t *yo = list ? sl->luma_offset_l1 : sl->luma_offset_l0;
         const int8_t (*cw)[2] = list ? sl->delta_chroma_weight_l1 : sl->delta_chroma_weight_l0;
         const int8_t (*co)[2] = list ? sl->ChromaOffsetL1 : sl->ChromaOffsetL0;
         EMIT(HCP_WEIGHTOFFSET_STATE, weight,
              weight.ReferencePictureListSelect = list;
              for (unsigned i = 0; i < count[list]; i++) {
                 weight.LumaOffsets[i].DeltaLumaWeightLX = (uint8_t)yw[i];
                 weight.LumaOffsets[i].LumaOffsetLX = (uint8_t)yo[i];
                 weight.LumaOffsets[i].LumaOffsetLXMSByte = yo[i] < 0 ? 255 : 0;
                 weight.ChromaOffsets[i].DeltaChromaWeightLX0 = (uint8_t)cw[i][0];
                 weight.ChromaOffsets[i].DeltaChromaWeightLX1 = (uint8_t)cw[i][1];
                 weight.ChromaOffsets[i].ChromaOffsetLX0 = (uint8_t)co[i][0];
                 weight.ChromaOffsets[i].ChromaOffsetLX1 = (uint8_t)co[i][1];
                 if (i & 1) {
                    weight.ChromaOffsetsExt[i/2].ChromaOffsetLX0MSBytei1 = co[i][0] < 0 ? 255 : 0;
                    weight.ChromaOffsetsExt[i/2].ChromaOffsetLX1MSBytei1 = co[i][1] < 0 ? 255 : 0;
                 } else {
                    weight.ChromaOffsetsExt[i/2].ChromaOffsetLX0MSBytei = co[i][0] < 0 ? 255 : 0;
                    weight.ChromaOffsetsExt[i/2].ChromaOffsetLX1MSBytei = co[i][1] < 0 ? 255 : 0;
                 }
              });
      }
      EMIT(HCP_BSD_OBJECT, bsd, bsd.IndirectBSDDataLength = info[n].length;
           bsd.IndirectBSDDataStartAddress = info[n].offset);
   }
   EMIT(VD_CONTROL_STATE, cs, cs.MemoryImplicitFlush = true);
   EMIT(VD_PIPELINE_FLUSH, flush,
        flush.HEVCPipelineDone = flush.HEVCPipelineCommandFlush = flush.VDCommandMessageParserDone = true);
   return dw - storage;
}
