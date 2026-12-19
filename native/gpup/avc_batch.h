// SPDX-License-Identifier: MIT
// Native AVC VDEnc, based on Mesa genX_cmd_video_enc.c (see MESA-NOTICES.txt).
#pragma once
#include <math.h>
#include <intel/vulkan/h264_vdenc_tables.h>

#if GFX_VERx10 == 120
#include "avc-lp.inc"
#endif
static unsigned encode_batch(struct gpup_encoder *e, uintptr_t input) {
   struct gpu *g=&e->gpu;
   unsigned index=e->frame%e->gop, slot=e->frame&1;
   unsigned mbw=e->w/16, mbh=(e->h+15)/16;
   uintptr_t base=(uintptr_t)g->mem+e->scratch_offset, dpb=base+ENC_SOURCE+e->source_size;
   uintptr_t ds=dpb+2*e->surface;
   uintptr_t output=(uintptr_t)enc_packet(e,e->batch_offset/ENC_SLOT);
   uint32_t *storage=(void *)enc_batch_mem(e), *dw=storage;
   struct bounds bounds=enc_bounds(e,input);
   struct GENX(MEMORYADDRESSATTRIBUTES) sys={.MOCS = MEDIA_MOCS};
   struct GENX(VDENC_SURFACE_CONTROL_BITS) attr={.MOCS = MEDIA_MOCS};
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(MI_FORCE_WAKEUP, power, power.MFXPowerWellControl=1; power.MaskBits=768);
   EMIT(VDENC_CONTROL_STATE, control, control.VdencInitialization=true);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   EMIT(MFX_PIPE_MODE_SELECT, m,
        m.StandardSelect=SS_AVC; m.CodecSelect=Encode;
        m.FrameStatisticsStreamOutEnable=true; m.PostDeblockingOutputEnable=true;
        m.VDEncMode=VM_VDEncMode; m.DecoderShortFormatMode=LongFormatDriverInterface);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   for (unsigned i=0;i<2;i++)
      EMIT(MFX_SURFACE_STATE, ss, ss.Width=e->w-1; ss.Height=(i ? e->h : 16*mbh)-1;
           ss.SurfaceID=i ? MFX_SourceInputPicture : MFX_ReferencePicture;
           ss.SurfaceFormat=MFX_PLANAR_420_8; ss.InterleaveChroma=1; ss.SurfacePitch=e->pitch-1;
           ss.TiledSurface=!(i && e->linear_input);
           ss.TileWalk=ss.TiledSurface ? TW_YMAJOR : TW_XMAJOR; ss.YOffsetforUCb=ss.YOffsetforVCr=e->uv);
   EMIT(MFX_PIPE_BUF_ADDR_STATE, b,
        b.PostDeblockingDestinationAddress=dpb+slot*e->surface;
        b.StreamOutDataDestinationAddress=base+ENC_STATUS;
        b.MBStatusBufferAddress=base+ENC_STATUS+64*UNIT;
        b.OriginalUncompressedPictureSourceAddress=input;
        b.IntraRowStoreScratchBufferAddress=base+2*UNIT;
        b.DeblockingFilterRowStoreScratchAddress=base+4*UNIT;
        b.PreDeblockingDestinationAttributes=b.PostDeblockingDestinationAttributes=
           b.IntraRowStoreScratchBufferAttributes=b.DeblockingFilterRowStoreScratchAttributes=
           b.MBStatusBufferAttributes=b.MBILDBStreamOutBufferAttributes=
           b.SecondMBILDBStreamOutBufferAttributes=b.ScaledReferenceSurfaceAttributes=
           b.OriginalUncompressedPictureSourceAttributes=b.StreamOutDataDestinationAttributes=
           b.ReferencePictureAttributes=sys;
        if (index) b.ReferencePictureAddress[0]=dpb+(!slot)*e->surface);
   EMIT(MFX_IND_OBJ_BASE_ADDR_STATE, b,
        b.MFXIndirectBitstreamObjectAttributes=b.MFXIndirectMVObjectAttributes=
           b.MFDIndirectITCOEFFObjectAttributes=b.MFDIndirectITDBLKObjectAttributes=
           b.MFCIndirectPAKBSEObjectAttributes=sys;
        b.MFCIndirectPAKBSEObjectAddress=output;
        b.MFCIndirectPAKBSEObjectUpperBound=output+ENC_OUTPUT-UNIT);
   EMIT(MFX_BSP_BUF_BASE_ADDR_STATE, b,
        b.BSDMPCRowStoreScratchBufferAddress=base+8*UNIT;
        b.BSDMPCRowStoreScratchBufferAttributes=b.MPRRowStoreScratchBufferAttributes=b.BitplaneReadBufferAttributes=sys);
   EMIT(VDENC_PIPE_MODE_SELECT, v,
        v.StandardSelect=SS_AVC; v.PAKChromaSubSamplingType=_420;
        v.SourceLumaPackedDataTLBPrefetchEnable=true; v.SourceChromaTLBPrefetchEnable=true;
        v.HzShift32Minus1Src=3; v.PrefetchOffsetforSource=4; v.FrameStatisticsStreamOutEnable=true);
   struct GENX(VDENC_SURFACE_STATE_FIELDS) surf={
      .Width=e->w-1, .Height=e->h-1, .SurfaceFormat=VDENC_PLANAR_420_8,
      .SurfacePitch=e->pitch-1, .TileWalk=TW_YMAJOR, .TiledSurface=true,
      .YOffsetforUCb=e->uv, .YOffsetforVCr=e->uv};
   EMIT(VDENC_SRC_SURFACE_STATE, src, src.SurfaceState=surf;
        if (e->linear_input) {
           src.SurfaceState.TiledSurface=false;
           src.SurfaceState.TileWalk=TW_XMAJOR;
        } src.SurfaceState.Colorspaceselection=1);
   surf.Height=16*mbh-1;
   EMIT(VDENC_REF_SURFACE_STATE, ref, ref.SurfaceState=surf);
   surf.Width=e->ds_w-1; surf.Height=e->ds_h-1; surf.SurfacePitch=e->ds_pitch-1;
   surf.YOffsetforUCb=surf.YOffsetforVCr=e->ds_h;
   EMIT(VDENC_DS_REF_SURFACE_STATE, scaled, scaled.SurfaceState0=surf);
   EMIT(VDENC_PIPE_BUF_ADDR_STATE, b,
        b.OriginalUncompressedPicture.Address=input;
        b.RowStoreScratchBuffer.Address=base+10*UNIT;
        b.VDEncStatisticsStreamOut.Address=base+ENC_STATUS+128*UNIT;
#if GFX_VERx10 >= 125
        b.IntraPredictionRowStoreBuffer.Address=base+2*UNIT;
        b.ColocatedMVAVCWriteBuffer.Address=ds+2*e->ds_size+slot*e->mv_size;
#endif
        b.ScaledReferenceSurface8X.Address=ds+slot*e->ds_size;
        if (index) {
           b.FWDREF0.Address=dpb+(!slot)*e->surface;
           b.DSFWDREF0.Address=ds+(!slot)*e->ds_size;
        }
        b.DSFWDREF0.PictureFields=attr;
        b.DSFWDREF1.PictureFields=attr;
#if GFX_VERx10 >= 125
        b.DSBWDREF0.PictureFields=attr;
#endif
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
#if GFX_VERx10 >= 125
        b.DSBWDREF04X.PictureFields=attr;
#endif
        b.VDEncLCUPAK_OBJ_CMDBuffer.PictureFields=attr;
        b.ScaledReferenceSurface8X.PictureFields=attr;
        b.ScaledReferenceSurface4X.PictureFields=attr;
        b.VP9SegmentationMapStreamInBuffer.PictureFields=attr;
        b.VP9SegmentationMapStreamOutBuffer.PictureFields=attr;
        b.VDEncTileRowStoreBuffer.PictureFields=attr;
        b.VDEncCumulativeCUCountStreamOutSurface.PictureFields=attr;
        b.VDEncPaletteModeStreamOutSurface.PictureFields=attr;
#if GFX_VERx10 >= 125
        b.IntraPredictionRowStoreBuffer.PictureFields=attr;
        b.ColocatedMVAVCWriteBuffer.PictureFields=attr;
        b.Additional4XDSFWDREF.PictureFields=attr;
#else
        b.VDEncCURecordStreamOutBuffer.PictureFields=attr;
#endif
        );
#if GFX_VERx10 == 120
   EMIT(VDENC_CONST_QPT_STATE, qpt, lp_qpt(&qpt, !index));
#endif
   EMIT(MFX_AVC_IMG_STATE, a,
        a.FrameWidth=mbw-1; a.FrameHeight=mbh-1; a.FrameSize=mbw*mbh;
        a.ImageStructure=FramePicture; a.FrameMBOnly=true; a._8x8IDCTTransformMode=true;
        a.Direct8x8Inference=true; a.EntropyCodingSyncEnable=true; a.MBMVFormat=FOLLOW;
        a.ChromaFormatIDC=1; a.MVUnpackedEnable=true;
        a.IntraMBMaxBitControl=a.InterMBMaxBitControl=true;
        a.FrameBitrateMaxReport=a.FrameBitrateMinReport=true;
        a.ForceIPCMControl=a.TrellisQuantizationChromaDisable=true;
        a.IntraMBConformanceMaxSize=2700; a.InterMBConformanceMaxSize=4095;
        a.FrameBitrateMinUnitMode=a.FrameBitrateMinUnit=1;
        a.FrameBitrateMax=(1<<14)-1; a.FrameBitrateMaxUnitMode=a.FrameBitrateMaxUnit=1;
        if (index) {
           a.NumberofReferenceFrames=1;
           a.NumberofActiveReferencePicturesfromL0=a.NumberofActiveReferencePicturesfromL1=1;
        }
        a.DeblockingFilterControlPresent=true;
        a.Log2MaxFrameNumber=a.Log2MaxPicOrderCountLSB=4);
#if GFX_VERx10 == 120
   EMIT(VDENC_IMG_STATE, img, lp_avc_image(&img, e, !index));
#else
   EMIT(VDENC_CMD3, c,
        for (unsigned i=0;i<22;i++) c.Values[i]=h264_vdenc_cmd3_table[index ? 2 : 0][e->qp][i];
        if (!index) c.Values[12]&=0xf0ff);
   uint32_t *image=dw;
   EMIT(VDENC_AVC_IMG_STATE, a,
        a.PictureType=!!index; a.Transform8x8Flag=true; a.SubpelMode=3;
        a.PictureWidth=mbw; a.PictureHeightMinusOne=mbh-1;
        a.MinQp=10; a.MaxQp=51; a.QpPrimeY=e->qp;
        a.POCNumberForCurrentPicture=2*index;
        if (index) {
           a.CollocMVWREn=true;
           a.FwdRefIdx1ReferencePicture=a.FwdRefIdx2ReferencePicture=15;
           a.POCNumberForFwdRef0=2*(index-1);
        });
   const uint32_t *cost=h264_vdenc_avc_img_state[3][!!index][0][0][0][0];
   for (unsigned i=0;i<19;i++) image[i+1]|=cost[i];
   image[8]=(image[8]&0xffff)|h264_vdenc_avc_img_state_dw8[51];
#endif
   static const unsigned matrices[]={AVC_4x4_Intra_MATRIX, AVC_4x4_Inter_MATRIX,
                                     AVC_8x8_Intra_MATRIX, AVC_8x8_Inter_MATRIX};
   for (unsigned i=0;i<4;i++)
      EMIT(MFX_QM_STATE, qm, qm.AVC=matrices[i];
           for (unsigned j=0;j<(i<2 ? 48u : 64u);j++) qm.ForwardQuantizerMatrix[j]=16);
   for (unsigned i=0;i<4;i++)
      EMIT(MFX_FQM_STATE, qm, qm.AVC=matrices[i];
           for (unsigned j=1;j<(i<2 ? 96u : 128u);j+=2) qm.QuantizerMatrix8x8[j]=16);
   if (index)
      EMIT(MFX_AVC_REF_IDX_STATE, r,
           for (unsigned i=1;i<32;i++) r.ReferenceListEntry[i]=0x80);
   EMIT(MFX_AVC_SLICE_STATE, a,
        a.SliceType=index ? 0 : 2;
        a.NumberofReferencePicturesinInterpredictionList0=!!index;
        a.SliceQuantizationParameter=e->qp;
        a.NextSliceVerticalPosition=mbh;
        a.CABACZeroWordInsertionEnable=a.EmulationByteSliceInsertEnable=1;
        a.SliceDataInsertionPresent=a.HeaderInsertionPresent=a.LastSliceGroup=1;
        a.RateControlPanicType=CBPPanic; a.RateControlTriggleMode=LooseRateControl;
        a.ResetRateControlCounter=true; a.RoundIntra=5; a.RoundIntraEnable=true; a.RoundInter=2);
   struct rbsp slice=slice_bits(e,index);
   for (unsigned i=0;i<2;i++) {
      unsigned count=i ? slice.bits : 8;
      unsigned words=(count+31)/32;
      struct GENX(MFX_PAK_INSERT_OBJECT) obj={GENX(MFX_PAK_INSERT_OBJECT_header)};
      obj.DWordLength=words;
      obj.LastHeader=i; obj.SliceHeaderIndicator=i;
      obj.DataBitsInLastDW=(count-1)%32+1;
      assert(dw+2+words <= storage+VIDEO_WORDS);
      GENX(MFX_PAK_INSERT_OBJECT_pack)(&bounds,dw,&obj);
      dw+=2;
      if (i) memcpy(dw,slice.data,words*4); else *dw=0;
      dw+=words;
   }
   EMIT(VDENC_WEIGHTSOFFSETS_STATE, a,
        a.WeightsForwardReference0=a.WeightsForwardReference1=a.WeightsForwardReference2=1;
        a.HEVCVP9WeightsBackwardReference0=1);
#if GFX_VERx10 == 120
   EMIT(VDENC_WALKER_STATE, a, a.NextSliceMBStartYPosition=mbh; a.TileWidth=e->w-1);
#else
   EMIT(VDENC_AVC_SLICE_STATE, a, a.RoundIntra=5; a.RoundIntraEnable=true;
        a.RoundInter=index ? 3 : 2);
   EMIT(VDENC_WALKER_STATE, a, a.NextSliceMBStartYPosition=mbh; a.FirstSuperSlice=1);
#endif
   EMIT(VD_PIPELINE_FLUSH, v, v.MFXPipelineDone=v.VDENCPipelineDone=true;
        v.VDCommandMessageParserDone=v.VDENCPipelineCommandFlush=true);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   // MFC_BITSTREAM_BYTECOUNT_FRAME, relative to this video engine.
   EMIT(MI_STORE_REGISTER_MEM, r, r.RegisterAddress=0x08a0; r.AddCSMMIOStartOffset=1;
        r.MemoryAddress=bounds.base+ENC_COUNT);
   return dw-storage;
}
