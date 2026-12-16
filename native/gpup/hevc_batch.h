// SPDX-License-Identifier: MIT
// GFX125 HEVC VDEnc/PAK, derived from Mesa genX_cmd_video_enc.c (see MESA-NOTICES.txt).
#pragma once
#include <math.h>
#define GFX_VERx10 125
#include <intel/vulkan/h265_vdenc_tables.h>
#undef GFX_VERx10
#include "hevc-state.inc"

static unsigned hevc_batch(struct gpup_encoder *e, uintptr_t input, const struct hevc_request *r) {
   const VAEncSliceParameterBufferHEVC *sl=&r->slice;
   bool key=r->pic.pic_fields.bits.idr_pic_flag;
   unsigned w=r->seq.pic_width_in_luma_samples, h=r->seq.pic_height_in_luma_samples;
   if (h==64) h=72; // Avoid single-row VDEnc stalls, see extend_sps().
   struct gpu *g=&e->gpu;
   unsigned slot=e->frame&1, depth=r->seq.seq_fields.bits.bit_depth_luma_minus8;
   uintptr_t base=(uintptr_t)g->mem, dpb=base+ENC_SOURCE+e->surface;
   uintptr_t ds=dpb+2*e->surface, mv=ds+2*e->ds_size;
   uintptr_t ds8=mv+2*e->mv_size, mb=ds8+2*e->ds8_size;
   uintptr_t output=base+g->span-ENC_OUTPUT;
   uint32_t *storage=(void *)g->mem, *dw=storage;
   struct bounds bounds={base,g->span,NULL,input};
   struct GFX125_MEMORYADDRESSATTRIBUTES sys={.MOCS=10}, tile={.MOCS=10,.TiledResourceMode=TRMODE_TILEF};
   struct GFX125_VDENC_SURFACE_CONTROL_BITS attr={.MOCS=10};
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(MI_FORCE_WAKEUP, p, p.MFXPowerWellControl=p.HEVCPowerWellControl=1; p.MaskBits=768);
   EMIT(VDENC_CONTROL_STATE, c, c.VdencInitialization=1);
   EMIT(VD_CONTROL_STATE, c, c.PipelineInitialization=1);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   EMIT(HCP_PIPE_MODE_SELECT, s, s.CodecSelect=Encode; s.CodecStandardSelect=HEVC;
        s.VDEncMode=VM_VDEncMode; s.PAKPipelineStreamOutEnable=s.PAKFrameLevelStreamOutEnable=true);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   unsigned ids[]={HCP_SourceInputPicture,HCP_CurrentDecodedPicture,HCP_ReferencePicture};
   for (unsigned i=0;i<3;i++)
      EMIT(HCP_SURFACE_STATE, ss, ss.SurfaceID=ids[i]; ss.SurfacePitch=e->pitch-1;
           ss.SurfaceFormat=depth?(i?P010Variant:P010):PLANAR_420_8; ss.YOffsetforUCb=ss.YOffsetforVCr=e->uv);

   // Scratch slots in [2, ENC_SOURCE/UNIT), independent of the reconstruction pair.
#define ROW_STORE(field,index) buf.field##Address=base+(2+2*(index))*UNIT; buf.field##AddressAttributes=sys
   EMIT(HCP_PIPE_BUF_ADDR_STATE, buf,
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
        buf.DecodedPictureAddressAttributes = tile;
        ROW_STORE(DeblockingFilterLineBuffer, 0);
        ROW_STORE(DeblockingFilterTileLineBuffer, 1);
        ROW_STORE(DeblockingFilterTileColumnBuffer, 2);
        ROW_STORE(MetadataLineBuffer, 3);
        ROW_STORE(MetadataTileLineBuffer, 4);
        ROW_STORE(MetadataTileColumnBuffer, 5);
        ROW_STORE(SAOLineBuffer, 6);
        ROW_STORE(SAOTileLineBuffer, 7);
        ROW_STORE(SAOTileColumnBuffer, 8);
        buf.CurrentMVTemporalBufferAddressAttributes = sys;
        buf.ReferencePictureAddressAttributes = tile;
        buf.CollocatedMVTemporalBufferAddressAttributes = sys;
        buf.DecodedPictureAddress=dpb+slot*e->surface;
        buf.CurrentMVTemporalBufferAddress=mv+slot*e->mv_size;
        buf.OriginalUncompressedPictureSourceAddress=input;
        // A low-delay picture can prefetch reference zero even for the first IDR.
        for (unsigned i=0;i<8;i++) {
           buf.ReferencePictureAddress[i]=dpb+(!slot)*e->surface;
           buf.CollocatedMVTemporalBufferAddress[i]=mv+(!slot)*e->mv_size;
        }
        buf.FrameStatisticsStreamOutDataDestinationBufferBaseAddress=base+48*UNIT;
        buf.SSESourcePixelRowStoreBufferBaseAddress=base+56*UNIT;
        buf.StreamOutDataDestinationAddress=base+64*UNIT;
        buf.DecodedPictureStatusBufferAddress=base+112*UNIT;
        buf.LCUILDBStreamOutBufferAddress=base+152*UNIT;
        buf.SAOStreamOutDataDestinationBufferBaseAddress=base+154*UNIT);
#undef ROW_STORE
   EMIT(HCP_IND_OBJ_BASE_ADDR_STATE, ind,
        ind.HCPIndirectCUObjectAddressAttributes = sys;
        ind.HCPPAKBSEObjectAddressAttributes = sys;
        ind.HCPVP9PAKCompressedHeaderSyntaxStreamInAddressAttributes = sys;
        ind.HCPVP9PAKProbabilityCounterStreamOutAddressAttributes = sys;
        ind.HCPVP9PAKProbabilityDeltasStreamInAddressAttributes = sys;
        ind.HCPVP9PAKTileRecordStreamOutAddressAttributes = sys;
        ind.HCPVP9PAKCULevelStatisticStreamOutAddressAttributes = sys;
        ind.HCPIndirectBitstreamObjectAddressAttributes = sys;
        ind.HCPIndirectCUObjectBaseAddress=mb;
        ind.HCPPAKBSEObjectBaseAddress=output;
        ind.HCPPAKBSEObjectAccessUpperBound=output+ENC_OUTPUT-UNIT);
   for (unsigned size=0;size<4;size++)
      for (unsigned pred=0;pred<2;pred++)
         EMIT(HCP_FQM_STATE, fqm, fqm.SizeID=size; fqm.IntraInter=pred;
              fqm.FQMDCValue=size<2?0:0x1000;
              for (unsigned n=1;n<(size?128:32);n+=2) fqm.QuantizerMatrix8x8[n]=16);
   for (unsigned size=0;size<4;size++)
      for (unsigned pred=0;pred<2;pred++)
         for (unsigned color=0;color<(size==3?1:3);color++)
            EMIT(HCP_QM_STATE, qm, qm.SizeID=size; qm.PredictionType=pred; qm.ColorComponent=color;
                 qm.DCCoefficient=size>1?16:0; for (unsigned n=0;n<(size?64:16);n++) qm.QuantizerMatrix8x8[n]=16);
   EMIT(VDENC_PIPE_MODE_SELECT, v,
        v.StandardSelect=SS_HEVC; v.PAKChromaSubSamplingType=_420;
        v.OutputRangeControlAfterColorSpaceConversion=1;
        v.BitDepth=depth;
        v.HMERegionPrefetchEnable=!v.TLBPrefetchEnable; v.TopPrefetchEnableMode=1;
        v.LeftPrefetchAtWrapAround=1; v.HzShift32Minus1=3;
        v.NumberofVerticalRequests=11; v.NumberofHorizontalRequests=2;
        v.SourceLumaPackedDataTLBPrefetchEnable=v.SourceChromaTLBPrefetchEnable=1;
        v.HzShift32Minus1Src=3; v.PrefetchOffsetforSource=4);
   struct GFX125_VDENC_SURFACE_STATE_FIELDS surf={
      .Width=w-1, .Height=h-1, .SurfaceFormat=depth?VDENC_P010:VDENC_PLANAR_420_8,
      .SurfacePitch=e->pitch-1, .TileWalk=TW_YMAJOR, .TiledSurface=true,
      .YOffsetforUCb=e->uv, .YOffsetforVCr=e->uv};
   EMIT(VDENC_SRC_SURFACE_STATE, src, src.SurfaceState=surf);
   if (depth) surf.SurfaceFormat=VDENC_P010_VARIANT;
   EMIT(VDENC_REF_SURFACE_STATE, ref, ref.SurfaceState=surf);
   surf.SurfaceFormat=VDENC_PLANAR_420_8;
   surf.Width=e->ds_w-1; surf.Height=e->ds_h-1; surf.SurfacePitch=e->ds_pitch-1;
   surf.YOffsetforUCb=surf.YOffsetforVCr=e->ds_h;
   EMIT(VDENC_DS_REF_SURFACE_STATE, scaled, scaled.SurfaceState1=surf;
        surf.Width=e->ds_w/2-1; surf.SurfacePitch=e->ds8_pitch-1; scaled.SurfaceState0=surf);
   EMIT(VDENC_PIPE_BUF_ADDR_STATE, b,
        b.OriginalUncompressedPicture.Address=input;
        b.RowStoreScratchBuffer.Address=base+24*UNIT;
        b.VDEncTileRowStoreBuffer.Address=base+26*UNIT;
        b.VDEncCumulativeCUCountStreamOutSurface.Address=base+28*UNIT;
        b.IntraPredictionRowStoreBuffer.Address=base+30*UNIT;
        b.VDEncStatisticsStreamOut.Address=base+32*UNIT;
        b.VDEncLCUPAK_OBJ_CMDBuffer.Address=mb;
        b.ScaledReferenceSurface8X.Address=ds8+slot*e->ds8_size;
        b.ScaledReferenceSurface4X.Address=ds+slot*e->ds_size;
        b.FWDREF0.Address=b.FWDREF1.Address=b.FWDREF2.Address=b.BWDREF0.Address=dpb+(!slot)*e->surface;
        b.DSFWDREF0.Address=b.DSFWDREF1.Address=b.DSBWDREF0.Address=ds8+(!slot)*e->ds8_size;
        b.DSFWDREF04X.Address=b.DSFWDREF14X.Address=b.DSBWDREF04X.Address=ds+(!slot)*e->ds_size;
        b.ColocatedMVReadBuffer.Address=mv+(!slot)*e->mv_size;
        b.DSFWDREF0.PictureFields=attr;
        b.DSFWDREF1.PictureFields=attr;
        b.DSBWDREF0.PictureFields=attr;
        b.OriginalUncompressedPicture.PictureFields=attr;
        b.StreamInDataPicture.PictureFields=attr;
        b.RowStoreScratchBuffer.PictureFields=attr;
        b.ColocatedMVReadBuffer.PictureFields=attr;
        b.FWDREF0.PictureFields=attr;
        b.FWDREF1.PictureFields=attr;
        b.FWDREF2.PictureFields=attr;
        b.BWDREF0.PictureFields=attr;
        b.VDEncStatisticsStreamOut.PictureFields=attr;
        b.DSFWDREF04X.PictureFields=attr;
        b.DSFWDREF14X.PictureFields=attr;
        b.DSBWDREF04X.PictureFields=attr;
        b.VDEncLCUPAK_OBJ_CMDBuffer.PictureFields=attr;
        b.ScaledReferenceSurface8X.PictureFields=attr;
        b.ScaledReferenceSurface4X.PictureFields=attr;
        b.VP9SegmentationMapStreamInBuffer.PictureFields=attr;
        b.VP9SegmentationMapStreamOutBuffer.PictureFields=attr;
        b.VDEncTileRowStoreBuffer.PictureFields=attr;
        b.VDEncCumulativeCUCountStreamOutSurface.PictureFields=attr;
        b.VDEncPaletteModeStreamOutSurface.PictureFields=attr;
        b.IntraPredictionRowStoreBuffer.PictureFields=attr;
        b.ColocatedMVAVCWriteBuffer.PictureFields=attr;
        b.Additional4XDSFWDREF.PictureFields=attr;
        );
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
        hevc_tuning(&c,key?0:2);
        c.Values11 |= key?0x80070700:0x87070700;
        c.Values16=(c.Values16 & 0xf0ff0000)|0xf003300;
        c.QpPrimeYAc=e->qp;
        c.FrameWidthInPixelsMinusOne=w-1; c.FrameHeightInPixelsMinusOne=h-1;
        c.PictureType=3; // Wa_22011549751, also for intra frames.
        if (!key) {
           c.Values57|=hevc_vdenc_cmd2_dw56_gen125[2][1][1];
           c.POCNumberForRefid0InL0=c.POCNumberForRefid0InL1=1;
           c.POCNumberForRefid1InL0=c.POCNumberForRefid1InL1=
              c.POCNumberForRefid2InL0=c.POCNumberForRefid2InL1=e->frame<16?e->frame:16;
           c.POCNumberForRefid3InL0=4; c.POCNumberForRefid3InL1=-4;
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
   struct GFX125_HCP_PAK_INSERT_OBJECT obj={GFX125_HCP_PAK_INSERT_OBJECT_header};
   obj.DWordLength=words;
   obj.LastHeader=obj.EndofSlice=obj.SliceHeaderIndicator=true;
   obj.DataBitsInLastDW=(r->slice_bits-1)%32+1;
   obj.HeaderLengthExcludedFromSize=ACCUMULATE;
   assert(dw+2+words<=storage+VIDEO_WORDS);
   GFX125_HCP_PAK_INSERT_OBJECT_pack(&bounds,dw,&obj);
   dw+=2;
   memcpy(dw,r->header,words*4);
   dw+=words;
   EMIT(VDENC_WEIGHTSOFFSETS_STATE, a,
        a.WeightsForwardReference0=a.WeightsForwardReference1=a.WeightsForwardReference2=1;
        a.HEVCVP9WeightsBackwardReference0=1);
   EMIT(VDENC_HEVC_VP9_TILE_SLICE_STATE, t, hevc_tile(&t,e->qp,w,h));
   EMIT(VDENC_WALKER_STATE, a,
        a.NextSliceMBLCUStartXPosition=(w+63)/64; a.NextSliceMBStartYPosition=(h+63)/64);
   EMIT(VD_PIPELINE_FLUSH, v, v.MFXPipelineDone=v.VDENCPipelineDone=true;
        v.VDCommandMessageParserDone=v.VDENCPipelineCommandFlush=true);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(VD_PIPELINE_FLUSH, v, v.HEVCPipelineDone=v.HEVCPipelineCommandFlush=v.VDCommandMessageParserDone=true);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=0);
   // HCP_FRAME_BYTE_COUNT, relative to this video engine.
   EMIT(MI_STORE_REGISTER_MEM, r0, r0.RegisterAddress=0x28a0;
        r0.AddCSMMIOStartOffset=1; r0.MemoryAddress=base+ENC_COUNT);
   return dw-storage;
}
