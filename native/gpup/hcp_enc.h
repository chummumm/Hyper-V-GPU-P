// SPDX-License-Identifier: MIT
// Common GFX125 HEVC/VP9 picture and VDEnc state. Based on Mesa
// genX_cmd_video_enc.c (see MESA-NOTICES.txt) and Intel's Xe-LPM+ layout.
#pragma once

enum { VP9_BINS = 36 * UNIT, VP9_PROBS = 38 * UNIT };
_Static_assert(208 * UNIT <= ENC_SOURCE, "HCP scratch overlaps input");

// Both codecs use one previous reconstruction and two sets of scaled
// references. The application input may have been imported from a dma-buf.
static uint32_t *hcp_enc_begin(struct gpup_encoder *e, uintptr_t input, unsigned w,
                               unsigned h, unsigned depth, enum enc_codec codec) {
   const bool vp9 = codec == ENC_VP9;
   assert(codec == ENC_HEVC || (vp9 && !depth));
   struct gpu *g=&e->gpu;
   unsigned slot=e->frame&1;
   uintptr_t base=(uintptr_t)g->mem+e->scratch_offset, dpb=base+ENC_SOURCE+e->source_size;
   uintptr_t ds=dpb+2*e->surface, mv=ds+2*e->ds_size;
   uintptr_t ds8=mv+2*e->mv_size, mb=ds8+2*e->ds8_size;
   uintptr_t output=(uintptr_t)enc_packet(e,e->batch_offset/ENC_SLOT);
   assert(mb+((w+63)/64)*((h+63)/64+1)*(5*8+64*64)<=output);
   uint32_t *storage=(void *)enc_batch_mem(e), *dw=storage;
   struct bounds bounds=enc_bounds(e,input);
   struct GENX(MEMORYADDRESSATTRIBUTES) sys={.MOCS = MEDIA_MOCS}, tile={.MOCS = MEDIA_MOCS,.TiledResourceMode=MEDIA_TILE_MODE};
   struct GENX(VDENC_SURFACE_CONTROL_BITS) attr={.MOCS = MEDIA_MOCS};
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(MI_FORCE_WAKEUP, p, p.MFXPowerWellControl=p.HEVCPowerWellControl=1; p.MaskBits=768);
   EMIT(VDENC_CONTROL_STATE, c, c.VdencInitialization=1);
   EMIT(VD_CONTROL_STATE, c, c.PipelineInitialization=1);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   EMIT(HCP_PIPE_MODE_SELECT, s, s.CodecSelect=Encode; s.CodecStandardSelect=vp9?VP9:HEVC;
        s.VDEncMode=VM_VDEncMode; s.PAKPipelineStreamOutEnable=s.PAKFrameLevelStreamOutEnable=!vp9);
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   static const unsigned hevc_ids[]={HCP_SourceInputPicture,HCP_CurrentDecodedPicture,HCP_ReferencePicture};
   static const unsigned vp9_ids[]={HCP_CurrentDecodedPicture,HCP_SourceInputPicture,HCP_PrevReferencePicture,
                                    HCP_GoldenReferencePicture,HCP_AltRefReferencePicture};
   const unsigned *ids=vp9?vp9_ids:hevc_ids;
   for (unsigned i=0;i<(vp9?5:3);i++)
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
        if (vp9) {
           buf.VP9ProbabilityBufferAddress=base+VP9_PROBS;
           buf.VP9SegmentIDBufferAddress=base+40*UNIT;
           buf.VP9HVDLineRowStoreBufferAddress=base+44*UNIT;
           buf.VP9HVDTileRowStoreBufferAddress=base+46*UNIT;
        }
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
        if (vp9) {
           ind.HCPVP9PAKCompressedHeaderSyntaxStreamInBaseAddress=base+VP9_BINS;
           ind.HCPVP9PAKProbabilityCounterStreamOutBaseAddress=base+156*UNIT;
           ind.HCPVP9PAKProbabilityDeltasStreamInBaseAddress=base+158*UNIT;
           ind.HCPVP9PAKTileRecordStreamOutBaseAddress=base+160*UNIT;
           ind.HCPVP9PAKCULevelStatisticStreamOutBaseAddress=base+162*UNIT;
        }
        ind.HCPIndirectCUObjectBaseAddress=mb;
        ind.HCPPAKBSEObjectBaseAddress=output;
        ind.HCPPAKBSEObjectAccessUpperBound=output+ENC_OUTPUT-UNIT);
   if (!vp9) {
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
   }
   EMIT(VDENC_PIPE_MODE_SELECT, v,
        v.StandardSelect=vp9?SS_VP9:SS_HEVC; v.PAKChromaSubSamplingType=_420;
        v.OutputRangeControlAfterColorSpaceConversion=1;
        v.BitDepth=depth;
        v.HMERegionPrefetchEnable=!v.TLBPrefetchEnable; v.TopPrefetchEnableMode=1;
        v.LeftPrefetchAtWrapAround=1; v.HzShift32Minus1=3;
        v.NumberofVerticalRequests=11; v.NumberofHorizontalRequests=2;
        v.SourceLumaPackedDataTLBPrefetchEnable=v.SourceChromaTLBPrefetchEnable=1;
        v.HzShift32Minus1Src=3; v.PrefetchOffsetforSource=4);
   struct GENX(VDENC_SURFACE_STATE_FIELDS) surf={
      .Width=w-1, .Height=h-1, .SurfaceFormat=depth?VDENC_P010:VDENC_PLANAR_420_8,
      .SurfacePitch=e->pitch-1, .TileWalk=TW_YMAJOR, .TiledSurface=true,
      .YOffsetforUCb=e->uv, .YOffsetforVCr=e->uv};
   EMIT(VDENC_SRC_SURFACE_STATE, src, src.SurfaceState=surf;
        if (vp9 && e->linear_input) {
           src.SurfaceState.TiledSurface=false;
           src.SurfaceState.TileWalk=TW_XMAJOR;
        });
   if (depth) surf.SurfaceFormat=VDENC_P010_VARIANT;
   EMIT(VDENC_REF_SURFACE_STATE, ref, ref.SurfaceState=surf);
   surf.SurfaceFormat=VDENC_PLANAR_420_8;
   surf.Width=e->ds_w-1; surf.Height=e->ds_h-1; surf.SurfacePitch=e->ds_pitch-1;
   surf.YOffsetforUCb=surf.YOffsetforVCr=e->ds_h;
   EMIT(VDENC_DS_REF_SURFACE_STATE, scaled, scaled.SurfaceState1=surf;
        surf.Width=e->ds_w/2-1; surf.SurfacePitch=e->ds8_pitch-1; scaled.SurfaceState0=surf);
   EMIT(VDENC_PIPE_BUF_ADDR_STATE, b,
        b.OriginalUncompressedPicture.Address=input;
        if (vp9) {
           b.VP9SegmentationMapStreamInBuffer.Address=base+180*UNIT;
           b.VP9SegmentationMapStreamOutBuffer.Address=base+192*UNIT;
        }
        b.RowStoreScratchBuffer.Address=base+24*UNIT;
        b.VDEncTileRowStoreBuffer.Address=base+26*UNIT;
        b.VDEncCumulativeCUCountStreamOutSurface.Address=base+28*UNIT;
#if GFX_VERx10 >= 125
        b.IntraPredictionRowStoreBuffer.Address=base+30*UNIT;
#endif
        b.VDEncStatisticsStreamOut.Address=base+32*UNIT;
        b.VDEncLCUPAK_OBJ_CMDBuffer.Address=mb;
        b.ScaledReferenceSurface8X.Address=ds8+slot*e->ds8_size;
        b.ScaledReferenceSurface4X.Address=ds+slot*e->ds_size;
        b.FWDREF0.Address=b.FWDREF1.Address=b.FWDREF2.Address=b.BWDREF0.Address=dpb+(!slot)*e->surface;
        b.DSFWDREF0.Address=b.DSFWDREF1.Address=ds8+(!slot)*e->ds8_size;
        b.DSFWDREF04X.Address=b.DSFWDREF14X.Address=ds+(!slot)*e->ds_size;
        b.ColocatedMVReadBuffer.Address=mv+(!slot)*e->mv_size;
        b.DSFWDREF0.PictureFields=attr;
        b.DSFWDREF1.PictureFields=attr;
#if GFX_VERx10 >= 125
        b.DSBWDREF0.Address=b.DSFWDREF0.Address;
        b.DSBWDREF04X.Address=b.DSFWDREF04X.Address;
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

   return dw;
}

static unsigned hcp_enc_finish(struct bounds bounds, uint32_t *dw, enum enc_codec codec) {
   uint32_t *storage=(void *)(uintptr_t)bounds.base;
   EMIT(VD_PIPELINE_FLUSH, v, v.MFXPipelineDone=v.VDENCPipelineDone=true;
        v.VDCommandMessageParserDone=v.VDENCPipelineCommandFlush=true);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   EMIT(VD_PIPELINE_FLUSH, v, v.HEVCPipelineDone=v.HEVCPipelineCommandFlush=v.VDCommandMessageParserDone=true);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=0);
   // HCP_VP9_ENC_BITSTREAM_BYTE_COUNT_FRAME or HCP_FRAME_BYTE_COUNT, relative to this video engine.
   EMIT(MI_STORE_REGISTER_MEM, r0, r0.RegisterAddress=codec==ENC_VP9?0x28e0:0x28a0;
        r0.AddCSMMIOStartOffset=1; r0.MemoryAddress=bounds.base+ENC_COUNT);
   return dw-storage;
}
