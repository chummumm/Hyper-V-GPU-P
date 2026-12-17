// SPDX-License-Identifier: MIT
// Native GFX125 AVC VDEnc, based on Mesa genX_cmd_video_enc.c (see MESA-NOTICES.txt).
#pragma once
#include "encode.h"
#define GFX_VERx10 125
#include <intel/vulkan/h264_vdenc_tables.h>
#undef GFX_VERx10

enum { ENC_COUNT = UNIT, ENC_STATUS = 16 * UNIT, ENC_SOURCE = ENC_STATUS + 3 * 64 * UNIT, ENC_OUTPUT = 16 * 1024 * 1024 };
struct gpup_encoder {
   struct gpu gpu;
   unsigned w, h, pitch, uv, surface, ds_w, ds_h, ds_pitch, ds_size, mv_size;
   unsigned ds8_pitch, ds8_size;
   unsigned qp, gop, frame, idr, crop_right;
   bool bt709, linear_input;
   unsigned resident_inputs;
   unsigned batch_offset, scratch_offset, source_size, ahead;
   unsigned fps_num, fps_den;
   const struct avc_request *avc;
   struct import_cache cache;
   struct gpu *pad_hw;
   struct gpup_frame padded;
};
struct rbsp { unsigned bits; uint8_t data[128]; };

static void bits(struct rbsp *p, unsigned n, uint32_t value) {
   assert(n <= 32 && p->bits + n <= 8 * sizeof p->data);
   while (n--) {
      unsigned i = p->bits++;
      p->data[i/8] |= ((value >> n) & 1u) << (7 - i%8);
   }
}
static void ue(struct rbsp *p, unsigned v) {
   unsigned n = 31 - __builtin_clz(v + 1);
   bits(p, 2*n+1, v+1);
}
static void se(struct rbsp *p, int v) { ue(p, v > 0 ? 2*v-1 : -2*v); }

static unsigned nal(uint8_t *dst, uint8_t type, struct rbsp *p) {
   bits(p, 1, 1);
   bits(p, (8-p->bits%8)%8, 0);
   memcpy(dst, "\0\0\0\1", 4);
   dst[4] = type;
   unsigned n = 5;
   for (unsigned i=0; i<p->bits/8; i++) {
      if (!dst[n-1] && !dst[n-2] && p->data[i] <= 3) dst[n++] = 3;
      dst[n++] = p->data[i];
   }
   return n;
}
static unsigned headers(const struct gpup_encoder *e, uint8_t *out) {
   struct rbsp s = {0}, p = {0};
   bits(&s, 8, 100); bits(&s, 8, 0); bits(&s, 8, 51);
   ue(&s,0); ue(&s,1); ue(&s,0); ue(&s,0); bits(&s,2,0);
   ue(&s,4); ue(&s,0); ue(&s,4); ue(&s,1); bits(&s,1,0);
   ue(&s,(e->w-1)/16); ue(&s,(e->h-1)/16);
   bits(&s,2,3);
   // Progressive 4:2:0 crop units are two luma samples on each axis.
   unsigned crop_bottom = (align_to(e->h, 16) - e->h) / 2;
   bits(&s,1,!!(e->crop_right || crop_bottom));
   if (e->crop_right || crop_bottom) {
      ue(&s,0); ue(&s,e->crop_right); ue(&s,0); ue(&s,crop_bottom);
   }
   // A raw AVC stream has no container time base. Preserve fractional
   // frame rates too. For progressive pictures a frame spans two ticks.
   bool timing = e->fps_num && e->fps_den;
   bits(&s,1,e->bt709 || timing);
   if (e->bt709 || timing) {
      bits(&s,2,0); // no aspect ratio or overscan
      bits(&s,1,e->bt709);
      if (e->bt709) {
         bits(&s,3,5); // unspecified format
         bits(&s,1,0); bits(&s,1,1); // limited range, colour description
         bits(&s,8,1); bits(&s,8,1); bits(&s,8,1);
      }
      bits(&s,1,0); // chroma_loc_info_present_flag
      bits(&s,1,timing);
      if (timing) {
         bits(&s,32,e->fps_den);
         bits(&s,32,2*e->fps_num);
         bits(&s,1,1);
      }
      bits(&s,4,0); // no HRD, picture structure or bitstream restriction
   }
   unsigned n = nal(out,0x67,&s);
   ue(&p,0); ue(&p,0); bits(&p,2,2);
   ue(&p,0); ue(&p,0); ue(&p,0); bits(&p,3,0);
   se(&p,0); se(&p,0); se(&p,0);
   bits(&p,3,4); bits(&p,2,2); se(&p,0);
   return n + nal(out+n,0x68,&p);
}

static struct rbsp slice_bits(const struct gpup_encoder *e, unsigned index) {
   struct rbsp slice={0};
   bits(&slice,24,1);
   bits(&slice,8,index ? 0x41 : 0x65);
   ue(&slice,0); ue(&slice,index ? 0 : 2); ue(&slice,0);
   // VA clients can supply their own SPS/PPS. Their muxer sees the very
   // same bytes before encoding begins. Match the signalled slice syntax.
   const struct avc_request *a=e->avc;
   bits(&slice,a ? a->frame_bits : 8,index);
   if (!index) ue(&slice,(e->frame/e->gop + e->idr)&1);
   if (!a || a->poc_bits) bits(&slice,a ? a->poc_bits : 8,index*2);
   if (index) {
      bits(&slice,3,0); // one L0, default ordering, sliding window
      ue(&slice,0);
   } else bits(&slice,2,0);
   se(&slice,(int)e->qp-(a ? (int)a->base_qp : 26));
   if (!a || a->deblock) {
      ue(&slice,0); se(&slice,0); se(&slice,0);
   }
   return slice;
}

// Only the CPU upload API needs a source plane. VA binds a PRIME
// input directly. Spend that space on the second packet instead.
// All GPU-only scratch and reconstruction surfaces are ordered by the
// same engine context, even across IDR and command-slot wraparound.
enum { ENC_SLOT = 2*UNIT };
static uint8_t *enc_batch_mem(struct gpup_encoder *e) {
   return e->gpu.mem+e->batch_offset;
}
static uint8_t *enc_packet(struct gpup_encoder *e, unsigned slot) {
   return e->gpu.mem+e->gpu.span-(1+slot)*ENC_OUTPUT;
}
static struct bounds enc_bounds(struct gpup_encoder *e, uintptr_t input) {
   return (struct bounds){(uintptr_t)enc_batch_mem(e),e->gpu.span-e->batch_offset,NULL,input};
}
static const struct gpup_frame *encoder_source(struct gpup_encoder *e, const struct gpup_frame *f,
                                                int fd, unsigned bytes) {
   if (fd>=0 && fd==f->prime && bytes==f->size && local_picture(&e->gpu,f)) {
      e->resident_inputs++;
      return f;
   }
   return get_image(&e->gpu,&e->cache,fd,bytes);
}
static unsigned enc_slot(struct session *s) {
   return s->enc.dual ? (s->enc.head+s->enc.queued)&1 : 0;
}
static struct encode_job *prepare_packet(struct session *s, bool key, unsigned qp) {
   struct gpup_encoder *e=s->enc.hw;
   unsigned slot=enc_slot(s);
   struct encode_job *j=&s->enc.jobs[slot];
   j->key=key;
   j->qp=qp;
   j->prefix_len=0;
   e->batch_offset=slot*ENC_SLOT;
   e->ahead=s->enc.queued;
   return j;
}

static unsigned encode_batch(struct gpup_encoder *e, uintptr_t input) {
   struct gpu *g=&e->gpu;
   unsigned index=e->frame%e->gop, slot=e->frame&1;
   unsigned mbw=e->w/16, mbh=(e->h+15)/16;
   uintptr_t base=(uintptr_t)g->mem+e->scratch_offset, dpb=base+ENC_SOURCE+e->source_size;
   uintptr_t ds=dpb+2*e->surface, mv=ds+2*e->ds_size;
   uintptr_t output=(uintptr_t)enc_packet(e,e->batch_offset/ENC_SLOT);
   uint32_t *storage=(void *)enc_batch_mem(e), *dw=storage;
   struct bounds bounds=enc_bounds(e,input);
   struct GFX125_MEMORYADDRESSATTRIBUTES sys={.MOCS=10};
   struct GFX125_VDENC_SURFACE_CONTROL_BITS attr={.MOCS=10};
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
   struct GFX125_VDENC_SURFACE_STATE_FIELDS surf={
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
        b.IntraPredictionRowStoreBuffer.Address=base+2*UNIT;
        b.ColocatedMVAVCWriteBuffer.Address=mv+slot*e->mv_size;
        b.ScaledReferenceSurface8X.Address=ds+slot*e->ds_size;
        if (index) {
           b.FWDREF0.Address=dpb+(!slot)*e->surface;
           b.DSFWDREF0.Address=ds+(!slot)*e->ds_size;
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
        );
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
      struct GFX125_MFX_PAK_INSERT_OBJECT obj={GFX125_MFX_PAK_INSERT_OBJECT_header};
      obj.DWordLength=words;
      obj.LastHeader=i; obj.SliceHeaderIndicator=i;
      obj.DataBitsInLastDW=(count-1)%32+1;
      assert(dw+2+words <= storage+VIDEO_WORDS);
      GFX125_MFX_PAK_INSERT_OBJECT_pack(&bounds,dw,&obj);
      dw+=2;
      if (i) memcpy(dw,slice.data,words*4); else *dw=0;
      dw+=words;
   }
   EMIT(VDENC_WEIGHTSOFFSETS_STATE, a,
        a.WeightsForwardReference0=a.WeightsForwardReference1=a.WeightsForwardReference2=1;
        a.HEVCVP9WeightsBackwardReference0=1);
   EMIT(VDENC_AVC_SLICE_STATE, a, a.RoundIntra=5; a.RoundIntraEnable=true;
        a.RoundInter=index ? 3 : 2);
   EMIT(VDENC_WALKER_STATE, a, a.NextSliceMBStartYPosition=mbh; a.FirstSuperSlice=1);
   EMIT(VD_PIPELINE_FLUSH, v, v.MFXPipelineDone=v.VDENCPipelineDone=true;
        v.VDCommandMessageParserDone=v.VDENCPipelineCommandFlush=true);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   // MFC_BITSTREAM_BYTECOUNT_FRAME, relative to this video engine.
   EMIT(MI_STORE_REGISTER_MEM, r, r.RegisterAddress=0x08a0; r.AddCSMMIOStartOffset=1;
        r.MemoryAddress=bounds.base+ENC_COUNT);
   return dw-storage;
}

enum enc_codec { ENC_AVC, ENC_HEVC, ENC_AV1, ENC_VP9 };
// The offline batch tests use the same offsets and allocation bounds as hardware.
static unsigned encoder_layout(struct gpup_encoder *e, enum enc_codec codec, bool tenbit) {
   unsigned w=e->w, h=e->h;
   e->pitch=align_to(w*(tenbit?2:1),128);
   e->uv=align_to(h,32);
   e->surface=align_to(e->pitch*(e->uv+align_to((h+1)/2,32)),UNIT);
   e->ds_w=((w+63)/64)*16;
   e->ds_h=align_to((((h+63)/64+1)/2)*16,32)*2;
   e->ds_pitch=align_to(e->ds_w,128);
   e->ds_size=align_to(e->ds_pitch*e->ds_h*3/2,UNIT);
   unsigned span=ENC_SOURCE+3*e->surface+2*e->ds_size+UNIT+ENC_OUTPUT;
   if (codec!=ENC_AVC) {
      unsigned cols=(w+63)/64, rows=(h+63)/64;
      e->ds8_pitch=align_to(cols*8,128);
      e->ds8_size=align_to(e->ds8_pitch*e->ds_h*3/2,UNIT);
      e->mv_size=align_to(cols*rows*2048,UNIT);
      // Two 8x references, then PAK objects (five 8-byte records and 64 CUs per CTU).
      span+=2*e->ds8_size+align_to(cols*(rows+1)*(5*8+64*64),UNIT);
   } else {
      e->mv_size=align_to(w/16*((h+15)/16)*128,UNIT);
   }
   span+=2*e->mv_size;
   // Keep both LAST and GOLDEN live while reconstructing the next frame.
   if (codec==ENC_AV1) span+=e->surface+e->ds_size+e->ds8_size+e->mv_size;
   return span;
}

static struct gpup_encoder *open_encoder_layout(int fd, unsigned w, unsigned h, unsigned qp,
                                                unsigned gop, enum enc_codec codec, bool tenbit,
                                                const struct session *session) {
   if (w<128 || w>3840 || w%16 || h<64 || h>2160 || h%2 || qp<10 || qp>51 || !gop || gop>120)
      return NULL;
   struct gpup_encoder *e=calloc(1,sizeof *e);
   if (!e) return NULL;
   e->gpu.fd=-1;
   e->cache.limit = MAX_SURFACES;
   e->w=w; e->h=h; e->qp=qp; e->gop=gop;
   unsigned span=encoder_layout(e,codec,tenbit);
   // AV1 needs its post-CDEF image even with a resident input.
   bool imported=session && (codec==ENC_AVC || codec==ENC_HEVC);
   e->source_size=imported ? 0 : e->surface;
   if (imported) span-=e->surface;
   if (session && session->enc.dual) {
      e->scratch_offset=ENC_SLOT;
      span+=ENC_SLOT+ENC_OUTPUT;
   }
   if (init_queue(&e->gpu,fd,span,GPUP_ENCODE,session ? session->shared : NULL)) { free(e); return NULL; }
   return e;
}

static struct gpup_encoder *open_encoder(int fd, unsigned w, unsigned h, unsigned qp, unsigned gop,
                                         enum enc_codec codec, bool tenbit) {
   return open_encoder_layout(fd,w,h,qp,gop,codec,tenbit,NULL);
}

struct gpup_encoder *gpup_encode_open(int fd, unsigned w, unsigned h, unsigned qp, unsigned gop) {
   return open_encoder(fd,w,h,qp,gop,ENC_AVC,false);
}

int gpup_encode_framerate(struct gpup_encoder *e, unsigned num, unsigned den) {
   if (!e || e->frame || !num || !den || num > 65535 || den > 65535) return -1;
   e->fps_num = num;
   e->fps_den = den;
   return 0;
}

static int avc_submit(struct gpup_encoder *e, uintptr_t src) {
   *(uint32_t *)(enc_batch_mem(e)+ENC_COUNT)=0;
   unsigned words=encode_batch(e,src);
   return words ? submit_slot(&e->gpu,words,GPUP_ENCODE,e->batch_offset,e->ahead) : -1;
}

static int avc_bytes(struct gpup_encoder *e, const uint8_t **out) {
   uint32_t *count=(void *)(e->gpu.mem+ENC_COUNT);
   uint8_t *bytes=e->gpu.mem+e->gpu.span-ENC_OUTPUT;
   unsigned n=*count;
   if (n<6 || n>ENC_OUTPUT-UNIT || memcmp(bytes,"\0\0\0\1",4)) {
      fprintf(stderr,"VDEnc invalid output n=%u prefix=%02x%02x%02x%02x%02x\n",
              n,bytes[0],bytes[1],bytes[2],bytes[3],bytes[4]);
      e->gpu.failed=true;
      return -1;
   }
   if (!(e->frame%e->gop)) {
      uint8_t h[512];
      unsigned extra=e->avc ? e->avc->len : headers(e,h);
      bytes-=extra;
      memcpy(bytes,e->avc ? e->avc->prefix : h,extra);
      n+=extra;
   }
   *out=bytes;
   e->frame++;
   return n;
}
static int encode_picture(struct gpup_encoder *e, uintptr_t src, const uint8_t **out) {
   if (avc_submit(e,src) || complete_hw(&e->gpu)) return -1;
   return avc_bytes(e,out);
}
int gpup_encode_nv12(struct gpup_encoder *e, const uint8_t *pixels, unsigned size, const uint8_t **out) {
   if (!e || !pixels || !out || size!=e->w*e->h*3/2 || e->gpu.failed) return -1;
   uint8_t *src=e->gpu.mem+ENC_SOURCE;
   for (unsigned j=0;j<e->h+e->h/2;j++) {
      unsigned row=j<e->h ? j : j-e->h+e->uv;
      unsigned start=row/32*e->pitch*32 + row%32/8*1024 + row%8/4*256 + row%4*16;
      for (unsigned x=0;x<e->w;x+=16) {
         unsigned off=start+x/128*4096+x%128/64*512+x%64/16*64;
         memcpy(src+off,pixels+j*e->w+x,16);
      }
   }
   return encode_picture(e,(uintptr_t)src,out);
}
int gpup_encode_prime(struct gpup_encoder *e, int fd, unsigned size, unsigned pitch,
                      unsigned uv_offset, const uint8_t **out) {
   if (!e || !out || size != e->surface || pitch != e->pitch || uv_offset != pitch * e->uv)
      return -1;
   struct gpup_frame *input = get_image(&e->gpu, &e->cache, fd, size);
   return input ? encode_picture(e, input->addr, out) : -1;
}

int gpup_encode_close(struct gpup_encoder *e) {
   if (!e) return -1;
   int rc = clear_imports(&e->gpu, &e->cache);
   if (e->pad_hw) {
      rc |= release_frame(e->pad_hw, &e->padded);
      rc |= gpup_3d_close(e->pad_hw);
   }
   if (e->cache.imports || e->resident_inputs)
      fprintf(stderr, "VDEnc imports=%llu hits=%llu evictions=%llu resident=%u\n",
              (unsigned long long)e->cache.imports, (unsigned long long)e->cache.reuse,
              (unsigned long long)e->cache.evictions,e->resident_inputs);
   rc |= shutdown_hw(&e->gpu);
   free(e);
   return rc;
}
