// SPDX-License-Identifier: MIT
// Single-tile AV1 VDEnc/AVP. Based on Mesa genX_cmd_video_enc.c, see MESA-NOTICES.txt.
#pragma once
#include <intel/vulkan/av1_vdenc_tables.h>
#include "av1-state.inc"
#include "av1_rdmult.h"

// GFX125 uses an on-chip cache line *index* for these slots. The select
// bit shares the memory attributes dword. Pack an empty address first so
// no cache offset can be mistaken for an application GPU virtual address.
// See Mesa ANV_AV1_ROWSTORE_* and Intel media-driver Xe_LPM_plus.
#if GFX_VERx10 == 125
static void av1_row_store(uint32_t *slot, unsigned line) {
   assert(!slot[0] && !slot[1] && (slot[2] & (1u<<12)) && line<=2370);
   slot[0]=line*64;
}
#endif

static unsigned av1_batch(struct gpup_encoder *e, uintptr_t input, const struct av1_enc_request *r,
                          bool tenbit) {
   const VAEncPictureParameterBufferAV1 *p=&r->pic;
   unsigned w=p->frame_width_minus_1+1, h=p->frame_height_minus_1+1, q=p->base_qindex;
   bool key=!p->picture_flags.bits.frame_type;
   // AV1 names refer to two alternating map slots. The output must not
   // alias either live reconstruction. CDF needs only the primary one.
   bool golden=!key && p->ref_frame_ctrl_l0.fields.search_idx1==4;
   unsigned slot=e->frame%3, last=(slot+2)%3, older=(slot+1)%3, cdf_out=e->frame&1;
   unsigned cols=(w+63)/64, rows=(h+63)/64;
   struct gpu *g=&e->gpu;
   uintptr_t base=(uintptr_t)g->mem, dpb=base+ENC_SOURCE+e->surface;
   uintptr_t ds=dpb+3*e->surface, mv=ds+3*e->ds_size, ds8=mv+3*e->mv_size;
   uintptr_t output=base+g->span-ENC_OUTPUT;
   uintptr_t mb=ds8+3*e->ds8_size;
   assert(mb+cols*rows*(5*8+64*64)<=output);
   // 0 commands, 1 count, 2..5 default and 6..7 rolling CDFs, 8..11 tile data,
   // 12..147 AVP lines, 148..167 external VDEnc rows, 168..207 statistics and CU output.
   _Static_assert(12*UNIT+AV1_LINES*AV1_LINE<=148*UNIT && 208*UNIT<=ENC_SOURCE, "AV1 scratch");
   uintptr_t defaults=base+2*UNIT, cdf=base+6*UNIT;
   if (key) av1_init_cdf(defaults);
   unsigned idx=q<=20?0:q<=60?1:q<=120?2:3;
   uintptr_t cu=base+192*UNIT;
   assert(cols*rows*64*8<=16*UNIT);
   uint32_t *storage=(void *)g->mem, *dw=storage;
   struct bounds bounds={base,g->span,NULL,input};
   struct GENX(MEMORYADDRESSATTRIBUTES) sys={.MOCS = MEDIA_MOCS}, tile={.MOCS = MEDIA_MOCS,.TiledResourceMode=MEDIA_TILE_MODE};
   struct GENX(VDENC_SURFACE_CONTROL_BITS) attr={.MOCS = MEDIA_MOCS};
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(MI_FORCE_WAKEUP, wake, wake.MFXPowerWellControl=wake.HEVCPowerWellControl=1;wake.MaskBits=768);
   EMIT(VDENC_CONTROL_STATE, c, c.VdencInitialization=1);
   EMIT(VDENC_PIPE_MODE_SELECT, v,
        v.StandardSelect=3; v.BitDepth=tenbit?2:0; v.PAKChromaSubSamplingType=_420;
        v.OutputRangeControlAfterColorSpaceConversion=1;
        v.HMERegionPrefetchEnable=!v.TLBPrefetchEnable; v.LeftPrefetchAtWrapAround=1;
        v.VerticalShift32Minus1=2; v.HzShift32Minus1=3;
        v.NumberofVerticalRequests=6; v.NumberofHorizontalRequests=2;
        // The generic packer initializes DW2 and DW3 with HEVC prefetch
        // values. Explicitly select the Xe_LPM_plus AV1 reference window.
        v.TopPrefetchEnableMode=0;
        v.SourceLumaPackedDataTLBPrefetchEnable=v.SourceChromaTLBPrefetchEnable=0;
        v.HzShift32Minus1Src=v.PrefetchOffsetforSource=0);
   struct GENX(VDENC_SURFACE_STATE_FIELDS) surf={
      .Width=w-1, .Height=h-1, .SurfaceFormat=tenbit?VDENC_P010:VDENC_PLANAR_420_8,
      .SurfacePitch=e->pitch-1, .TileWalk=TW_YMAJOR, .TiledSurface=true,
      .YOffsetforUCb=e->uv, .YOffsetforVCr=e->uv};
   EMIT(VDENC_SRC_SURFACE_STATE, src, src.SurfaceState=surf;
        if (e->linear_input) {
           src.SurfaceState.TiledSurface=false;
           src.SurfaceState.TileWalk=TW_XMAJOR;
        }
        src.SurfaceState.Colorspaceselection=1; src.SurfaceState.ChromaDownsampleFilterControl=7);
   if (tenbit) surf.SurfaceFormat=VDENC_P010_VARIANT;
   EMIT(VDENC_REF_SURFACE_STATE, ref, ref.SurfaceState=surf);
   surf.SurfaceFormat=VDENC_PLANAR_420_8;
   surf.Width=e->ds_w-1; surf.Height=e->ds_h-1; surf.SurfacePitch=e->ds_pitch-1;
   surf.YOffsetforUCb=surf.YOffsetforVCr=e->ds_h;
   EMIT(VDENC_DS_REF_SURFACE_STATE, scaled, scaled.SurfaceState1=surf;
        surf.Width=e->ds_w/2-1; surf.SurfacePitch=e->ds8_pitch-1; scaled.SurfaceState0=surf);
#if GFX_VERx10 == 125
   uint32_t *vdenc=dw;
#endif
   EMIT(VDENC_PIPE_BUF_ADDR_STATE, b,
        b.OriginalUncompressedPicture.Address=input;
        b.VDEncTileRowStoreBuffer.Address=base+168*UNIT;
        b.VDEncCumulativeCUCountStreamOutSurface.Address=base+170*UNIT;
        b.VDEncStatisticsStreamOut.Address=base+172*UNIT;
        b.VDEncLCUPAK_OBJ_CMDBuffer.Address=mb;
        b.WeightsHistogramStreamOutOffset=192;
        b.ScaledReferenceSurface8X.Address=ds8+slot*e->ds8_size;
        b.ScaledReferenceSurface4X.Address=ds+slot*e->ds_size;
        // Keep speculative HME reads inside valid allocations too. The
        // key frame writes slot zero. The other bank is resident, distinct
        // from the outputs and initialized to zero before the first use.
        // FWDREF1 selects GOLDEN only when the caller provided it.
        b.FWDREF0.Address=b.FWDREF1.Address=b.FWDREF2.Address=b.BWDREF0.Address=dpb+last*e->surface;
        b.DSFWDREF0.Address=b.DSFWDREF1.Address=b.DSBWDREF0.Address=ds8+last*e->ds8_size;
        b.DSFWDREF04X.Address=b.DSFWDREF14X.Address=b.DSBWDREF04X.Address=ds+last*e->ds_size;
        b.Additional4XDSFWDREF.Address=ds+last*e->ds_size;
        b.ColocatedMVReadBuffer.Address=mv+last*e->mv_size;
        if (golden) {
           b.FWDREF1.Address=dpb+older*e->surface;
           b.DSFWDREF1.Address=ds8+older*e->ds8_size;
           b.DSFWDREF14X.Address=ds+older*e->ds_size;
        }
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
#if GFX_VERx10 == 125
        b.RowStoreScratchBuffer.PictureFields.CacheSelect=1;
        b.IntraPredictionRowStoreBuffer.PictureFields.CacheSelect=1;
#else
        b.RowStoreScratchBuffer.Address=base+148*UNIT;
        b.IntraPredictionRowStoreBuffer.Address=base+158*UNIT;
#endif
        );
#if GFX_VERx10 == 125
   av1_row_store(vdenc+16,2370);
   av1_row_store(vdenc+77,384);
#endif
   EMIT(AVP_VD_CONTROL_STATE, vd, vd.VDControlState.PipelineInitialization=1);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   EMIT(AVP_PIPE_MODE_SELECT, mode,
        mode.CodecSelect=Encode; mode.VDENCMode=1;
        mode.DownscaledSourcePixelPrefetchLength=4; mode.DownscaledSourcePixelPrefetchEnable=1);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   static const unsigned surface_ids[]={1,3,0,15,6,7,8,9,10,11,12,13};
   for (unsigned i=0; i<(key?4:12); i++)
      EMIT(AVP_SURFACE_STATE, ss,
           ss.SurfaceID=surface_ids[i]; // Xe_LPM_plus uses P010 variant (3) for the reconstruction and references.
           ss.SurfaceFormat=tenbit?(i<2?AVP_P010:3):AVP_PLANAR_420_8;
           ss.SurfacePitchMinus1=e->pitch-1; ss.YOffsetforUCb=ss.YOffsetforVCr=e->uv);
#if GFX_VERx10 == 125
   uint32_t *avp=dw;
#endif
   EMIT(AVP_PIPE_BUF_ADDR_STATE, buf,
        buf.DecodedOutputFrameBufferAddress=dpb+slot*e->surface;
        buf.DecodedOutputFrameBufferAddressAttributes=tile;
        buf.CurrentFrameMVWriteBufferAddress=mv+slot*e->mv_size;
        buf.CurrentFrameMVWriteBufferAddressAttributes=sys;
        buf.ReferencePictureAttributes=tile;
        buf.CollocatedMVTemporalBufferAttributes=sys;
        // Mirror Intel Av1ReferenceFrames::AVP_PIPE_BUF_ADDR_STATE. Even
        // an intra picture gets a valid fallback for all eight slots. No
        // slot may point outside our reconstruction and motion-vector pool.
        for (unsigned i=0; i<8; i++) {
           unsigned ref=key || !i ? slot : (golden && i==4 ? older : last);
           buf.ReferencePictureAddress[i]=dpb+ref*e->surface;
           buf.CollocatedMVTemporalBufferAddress[i]=mv+ref*e->mv_size;
        }
        buf.CDFTablesInitializationBufferAddress=key?defaults+idx*UNIT:cdf+(!cdf_out)*UNIT;
        buf.CDFTablesInitializationBufferAddressAttributes=sys;
        buf.CDFTablesBackwardAdaptationBufferAddress=cdf+cdf_out*UNIT;
        buf.CDFTablesBackwardAdaptationBufferAddressAttributes=sys;
        av1_external_lines(&buf,base+12*UNIT,sys);
        buf.OriginalUncompressedPictureSourceBufferAddress=input;
        buf.DownscaledUncompressedPictureSourceBufferAddress=input;
        buf.OriginalUncompressedPictureSourceBufferAddressAttributes=sys;
        buf.DownscaledUncompressedPictureSourceBufferAddressAttributes=sys;
        buf.TileSizeStreamoutBufferAddress=base+8*UNIT;
        buf.TileSizeStreamoutBufferAddressAttributes=sys;
        buf.IntraBCDecodedOutputFrameBufferAddressAttributes=tile;
        buf.AV1SegmentIDReadBufferAddressAttributes=buf.AV1SegmentIDWriteBufferAddressAttributes=sys;
        buf.TileStatisticsStreamoutBufferAddressAttributes=buf.CUStreamoutBufferAddressAttributes=sys;
        buf.SSELineReadWriteBufferAddressAttributes=buf.SSETileLineReadWriteBufferAddressAttributes=sys;
        buf.TileStatisticsStreamoutBufferAddress=base+176*UNIT;
        buf.SSELineReadWriteBufferAddress=base+180*UNIT;
        buf.SSETileLineReadWriteBufferAddress=base+186*UNIT;
#if GFX_VERx10 == 125
        buf.BitstreamLineRowstoreBufferAddress=buf.IntraPredictionLineRowstoreBufferAddress=0;
        buf.SpatialMotionVectorLineBufferAddress=buf.CDEFFilterLineBufferAddress=0;
        buf.DeblockerFilterLineYBufferAddress=buf.DeblockerFilterLineUBufferAddress=buf.DeblockerFilterLineVBufferAddress=0;
        buf.BitstreamLineRowstoreBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
        buf.IntraPredictionLineRowstoreBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
        buf.SpatialMotionVectorLineBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
        buf.CDEFFilterLineBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
        buf.DeblockerFilterLineYBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
        buf.DeblockerFilterLineUBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
        buf.DeblockerFilterLineVBufferAddressAttributes.RowStoreScratchBufferCacheSelect=1;
#endif
        buf.CUStreamoutBufferAddress=cu;
        // The input is imported, so the internal source slot is available as a
        // full-size auxiliary reconstruction target.
        buf.PostCDEFPixelsBufferAddress=base+ENC_SOURCE;
        buf.PostCDEFPixelsBufferAddressAttributes=tile);
#if GFX_VERx10 == 125
   av1_row_store(avp+62,0);
   av1_row_store(avp+68,384);
   av1_row_store(avp+74,128);
   av1_row_store(avp+92,640);
   av1_row_store(avp+95,1344);
   av1_row_store(avp+98,1536);
   av1_row_store(avp+119,1728);
#endif
   EMIT(AVP_IND_OBJ_BASE_ADDR_STATE, ind,
        ind.AVPIndirectBitstreamObjectBaseAddress=output;
        ind.AVPIndirectBitstreamObjectAccessUpperBound=output+ENC_OUTPUT-UNIT;
        ind.AVPIndirectBitstreamObjectAddressAttributes=sys;
        ind.AVPIndirectCUObjectMemoryAddressAttributes=sys);
   EMIT(AVP_PIC_STATE, pic,
        pic.FrameWidth=w-1; pic.FrameHeight=h-1;
        pic.SequencePixelBitDepthIdc=tenbit?SeqPix_10bit:SeqPix_8bit;
        pic.SequenceChromaSubSamplingFormat=SS_420;
        pic.SequenceEnableOrderHintFlag=1; pic.SequenceOrderHintBitsMinus1=7;
        // InitArlMediaWa inherits Wa_15013355402 from MTL. Follow
        // Av1BasicFeature::AVP_PIC_STATE for short predicted pictures.
        pic.MinFrameSizeUnits=3; pic.MinFrameSize=13*64/16;
#if GFX_VERx10 == 125
        pic.HeaderPresentFlag=1;
#endif
        pic.FrameType=!key; pic.IntraOnlyFlag=pic.ErrorResilientModeFlag=key;
        pic.PrimaryReferenceFrameIdx=p->primary_ref_frame;
        pic.rdmult=av1_rd_mult[tenbit][q]; pic.BaseQindex=q; pic.CurrentFrameOrderHint=p->order_hint;
        pic.UseCDEFFilterFlag=r->seq.seq_fields.bits.enable_cdef;
        pic.FrameTransformMode=2; pic.McompFilterType=p->interpolation_filter;
        pic.ReferenceFrameOrderHint[0]=p->order_hint;
        pic.ReferenceFrameSide=key?254:0;
        if (!key) {
           for (unsigned i=1;i<8;i++) pic.ReferenceFrameOrderHint[i]=(uint8_t)(p->order_hint-1);
           pic.ReferenceFrameIdx1=pic.ReferenceFrameIdx2=pic.ReferenceFrameIdx3=p->ref_frame_idx[0];
           pic.ReferenceFrameIdx4=p->ref_frame_idx[3]; pic.ReferenceFrameIdx5=p->ref_frame_idx[4];
           if (golden) pic.ReferenceFrameOrderHint[4]=(uint8_t)(p->order_hint-2);
           pic.ReferenceFrameIdx6=pic.ReferenceFrameIdx7=p->ref_frame_idx[0];
        }
        av1_same_size_refs(&pic,w,h));
   EMIT(AVP_INTER_PRED_STATE, inter, (void)inter);
   EMIT(AVP_SEGMENT_STATE, seg,
        seg.SegmentLumaYQMLevel=seg.SegmentChromaUQMLevel=seg.SegmentChromaVQMLevel=15);
   EMIT(AVP_INLOOP_FILTER_STATE, fil,
        fil.DeblockerFilterRefDeltas0=1; fil.DeblockerFilterRefDeltas4=-1;
        fil.DeblockerFilterRefDeltas6=fil.DeblockerFilterRefDeltas7=-1);
   EMIT(AVP_TILE_CODING, t,
        t.TileWidthinSBMinus1=cols-1; t.TileHeightinSBMinus1=rows-1;
        t.FirstTileinaFrame=t.IsLastTileofRowFlag=t.IsLastTileofColumnFlag=1;
        t.IsStartTileofTileGroupFlag=t.IsEndTileofTileGroupFlag=t.IsLastTileofFrameFlag=1;
        t.NumberofActiveBEPipes=1);
   // A single tile has no start/end bits. Patch the length after completion.
   static const uint8_t tile_header[]={0x22,0x80,0x80,0x80,0};
   for (unsigned i=0;i<2;i++) {
      unsigned len=i?sizeof tile_header:r->header_len, count=(len+3)/4;
      struct GENX(AVP_PAK_INSERT_OBJECT) pak={GENX(AVP_PAK_INSERT_OBJECT_header)};
      pak.LastHeader=i; pak.DWordLength=count; pak.DataBitsInLastDW=(len%4?len%4:4)*8;
      assert(dw+count+2<=storage+VIDEO_WORDS);
      GENX(AVP_PAK_INSERT_OBJECT_pack)(&bounds,dw,&pak);
      dw[1+count]=0;
      memcpy(dw+2,i?tile_header:r->header,len);
      dw+=count+2;
   }
   EMIT(VDENC_WEIGHTSOFFSETS_STATE, a,
        a.WeightsForwardReference0=a.WeightsForwardReference1=a.WeightsForwardReference2=1;
        a.HEVCVP9WeightsBackwardReference0=1;
        a.CbWeightsForwardReference0=a.CbWeightsForwardReference1=a.CbWeightsForwardReference2=1;
        a.CrWeightsForwardReference0=a.CrWeightsForwardReference1=a.CrWeightsForwardReference2=1;
        a.CbWeightsBackwardReference0=a.CrWeightsBackwardReference0=1);
   EMIT(VDENC_CMD1, c, av1_costs(&c,q,key));
   EMIT(VDENC_HEVC_VP9_TILE_SLICE_STATE, t,
        t.TileWidth=w-1; t.TileHeight=h-1;
        t.StreaminOffsetEnable=t.RowStoreOffsetEnable=t.TileStreamoutOffsetEnable=t.LCUStreamOutOffsetEnable=1;
        t.TileCumulativeCUCountStreamoutOffsetEnable=1;
        t.TileSliceParam12=t.TileSliceParam16=t.TileSliceParam17=t.TileSliceParam18=0x3f;
        t.TileSliceParam11=2);
   EMIT(VDENC_CMD2, c,
        c.FrameWidthInPixelsMinusOne=align_to(w,8)-1;
        c.FrameHeightInPixelsMinusOne=align_to(h,8)-1; c.PictureType=key?0:1;
        av1_tuning(&c,q,key,p->ref_frame_idx[0],golden));
   EMIT(VDENC_WALKER_STATE, a, a.FirstSuperSlice=1;
        a.NextSliceMBLCUStartXPosition=cols; a.NextSliceMBStartYPosition=rows);
   // Xe_LPM_plus VD_PIPELINE_FLUSH.DW1 assigns bits 6/21 to AVP
   // (5/20 are HuC). The generic gen125 packer uses an earlier layout.
   // Match Av1VdencPkt::waitVdenc, then waitAvp below.
   const uint32_t avp_finish=(1u<<6)|(1u<<21);
   EMIT(VD_PIPELINE_FLUSH, v, v.VDENCPipelineDone=v.VDCommandMessageParserDone=v.VDENCPipelineCommandFlush=1);
   dw[-1]|=avp_finish;
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(VD_PIPELINE_FLUSH, v, v.VDCommandMessageParserDone=1);
   dw[-1]|=avp_finish;
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=0);
   return dw-storage;
}
