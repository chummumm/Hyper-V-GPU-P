// SPDX-License-Identifier: MIT
// GFX125 HEVC VDEnc/PAK, derived from Mesa genX_cmd_video_enc.c (see MESA-NOTICES.txt).
#pragma once
#include "hcp_enc.h"
#include <math.h>
#include <intel/vulkan/h265_vdenc_tables.h>
#if GFX_VERx10 == 120
#include "hevc-lp.inc"
#else
#include "hevc-state.inc"
#endif

static unsigned hevc_batch(struct gpup_encoder *e, uintptr_t input, const struct hevc_request *r) {
   const VAEncSliceParameterBufferHEVC *sl=&r->slice;
   bool key=r->pic.pic_fields.bits.idr_pic_flag;
   unsigned w=r->seq.pic_width_in_luma_samples, h=r->seq.pic_height_in_luma_samples;
   if (h==64) h=72; // Avoid single-row VDEnc stalls, see extend_sps().
   unsigned depth=r->seq.seq_fields.bits.bit_depth_luma_minus8;
   uint32_t *storage=(void *)enc_batch_mem(e);
   struct bounds bounds=enc_bounds(e,input);
   uint32_t *dw=hcp_enc_begin(e,input,w,h,depth,ENC_HEVC);
   EMIT(VDENC_CMD1, c, hevc_costs(&c,e->qp,key));
   EMIT(HCP_PIC_STATE, p,
        p.FrameWidthInMinimumCodingBlockSize=w/8-1; p.FrameHeightInMinimumCodingBlockSize=h/8-1;
        p.LCUSize=3; p.MaxTUSize=3; p.ChromaSubsampling=1;
        p.AMPEnable=r->seq.seq_fields.bits.amp_enabled_flag;
        p.StrongIntraSmoothingEnable=r->seq.seq_fields.bits.strong_intra_smoothing_enabled_flag;
        p.IntraMaxTransformHierarchyDepth=r->seq.max_transform_hierarchy_depth_intra;
        p.InterMaxTransformHierarchyDepth=r->seq.max_transform_hierarchy_depth_inter;
        p.LumaBitDepth=p.ChromaBitDepth=depth;
        p.LCUMaxBitSizeAllowed=(64*64*3/2*(8+depth)*5/3)&0xffff;
        p.FirstSliceSegmentInPic=p.SSEEnable=p.RhoDomainRateControlEnable=p.FractionalQPAdjustmentEnable=true;
        p.RhoDomainFrameLevelQP=r->pic.pic_init_qp);
   EMIT(VDENC_CMD2, c,
#if GFX_VERx10 >= 125
        hevc_tuning(&c,key?0:2);
        c.Values11 |= key?0x80070700:0x87070700;
#else
        hevc_tuning(&c,key?0:2,e->qp);
        c.Values11 |= 0x80070700;
#endif
        c.Values16=(c.Values16 & 0xf0ff0000)|0xf003300;
        c.QpPrimeYAc=e->qp;
        c.FrameWidthInPixelsMinusOne=w-1; c.FrameHeightInPixelsMinusOne=h-1;
        c.PictureType=(GFX_VERx10 < 125 && key)?0:3; // Wa_22011549751, also for intra frames.
        if (!key) {
#if GFX_VERx10 >= 125
           c.Values57|=hevc_vdenc_cmd2_dw56_gen125[2][1][1];
#else
           c.Values4|=0xfc040000;
#endif
           c.POCNumberForRefid0InL0=c.POCNumberForRefid0InL1=1;
           c.POCNumberForRefid1InL0=c.POCNumberForRefid1InL1=
              c.POCNumberForRefid2InL0=c.POCNumberForRefid2InL1=e->frame<16?e->frame:16;
#if GFX_VERx10 >= 125
           c.POCNumberForRefid3InL0=4; c.POCNumberForRefid3InL1=-4;
#endif
           c.SubPelMode=3;
        });
   if (!key)
      for (unsigned list=0;list<2;list++)
         EMIT(HCP_REF_IDX_STATE, ref,
              ref.ReferencePictureListSelect=list;
              ref.ReferenceListEntry[0].ReferencePicturetbValue=1;
              ref.ReferenceListEntry[0].TopField=1);
   EMIT(HCP_SLICE_STATE, slice,
        slice.SliceType=sl->slice_type; slice.LastSlice=1;
        slice.SliceQP=e->qp;
        slice.SliceLoopFilterEnable=sl->slice_fields.bits.slice_loop_filter_across_slices_enabled_flag;
        slice.SliceHeaderDisableDeblockingFilter=sl->slice_fields.bits.slice_deblocking_filter_disabled_flag;
        slice.CollocatedFromL0=sl->slice_fields.bits.collocated_from_l0_flag;
        slice.LowDelay=1; slice.MaxMergeIndex=sl->max_num_merge_cand-1;
        slice.RoundInter=4; slice.RoundIntra=10;
        slice.EmulationByteSliceInsertEnable=slice.SliceDataInsertionPresent=slice.HeaderInsertionPresent=1);
   unsigned words=(r->slice_bits+31)/32;
   struct GENX(HCP_PAK_INSERT_OBJECT) obj={GENX(HCP_PAK_INSERT_OBJECT_header)};
   obj.DWordLength=words;
   obj.LastHeader=obj.EndofSlice=obj.SliceHeaderIndicator=true;
   obj.DataBitsInLastDW=(r->slice_bits-1)%32+1;
   obj.HeaderLengthExcludedFromSize=ACCUMULATE;
   assert(dw+2+words<=storage+VIDEO_WORDS);
   GENX(HCP_PAK_INSERT_OBJECT_pack)(&bounds,dw,&obj);
   dw+=2;
   memcpy(dw,r->header,words*4);
   dw+=words;
   EMIT(VDENC_WEIGHTSOFFSETS_STATE, a,
        a.WeightsForwardReference0=a.WeightsForwardReference1=a.WeightsForwardReference2=1;
        a.HEVCVP9WeightsBackwardReference0=1);
#if GFX_VERx10 == 120
   EMIT(VDENC_WALKER_STATE, a,
        a.TileWidth=w-1; a.TileHeight=h-1;
        a.NextSliceMBLCUStartXPosition=(w+63)/64; a.NextSliceMBStartYPosition=(h+63)/64);
#else
   EMIT(VDENC_HEVC_VP9_TILE_SLICE_STATE, t, hevc_tile(&t,e->qp,w,h));
   EMIT(VDENC_WALKER_STATE, a,
        a.NextSliceMBLCUStartXPosition=(w+63)/64; a.NextSliceMBStartYPosition=(h+63)/64);
#endif
   return hcp_enc_finish(bounds,dw,ENC_HEVC);
}
