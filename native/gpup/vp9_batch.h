// SPDX-License-Identifier: MIT
#pragma once
#include "hcp_enc.h"
#include "vp9_pak.h"
// Xe-LPM+ costs from Intel media-driver (see VP9-NOTICES.txt).
static const uint16_t vp9_ac[256] = {
      4,       8,    9,   10,   11,   12,   13,   14,
      15,     16,   17,   18,   19,   20,   21,   22,
      23,     24,   25,   26,   27,   28,   29,   30,
      31,     32,   33,   34,   35,   36,   37,   38,
      39,     40,   41,   42,   43,   44,   45,   46,
      47,     48,   49,   50,   51,   52,   53,   54,
      55,     56,   57,   58,   59,   60,   61,   62,
      63,     64,   65,   66,   67,   68,   69,   70,
      71,     72,   73,   74,   75,   76,   77,   78,
      79,     80,   81,   82,   83,   84,   85,   86,
      87,     88,   89,   90,   91,   92,   93,   94,
      95,     96,   97,   98,   99,  100,  101,  102,
      104,   106,  108,  110,  112,  114,  116,  118,
      120,   122,  124,  126,  128,  130,  132,  134,
      136,   138,  140,  142,  144,  146,  148,  150,
      152,   155,  158,  161,  164,  167,  170,  173,
      176,   179,  182,  185,  188,  191,  194,  197,
      200,   203,  207,  211,  215,  219,  223,  227,
      231,   235,  239,  243,  247,  251,  255,  260,
      265,   270,  275,  280,  285,  290,  295,  300,
      305,   311,  317,  323,  329,  335,  341,  347,
      353,   359,  366,  373,  380,  387,  394,  401,
      408,   416,  424,  432,  440,  448,  456,  465,
      474,   483,  492,  501,  510,  520,  530,  540,
      550,   560,  571,  582,  593,  604,  615,  627,
      639,   651,  663,  676,  689,  702,  715,  729,
      743,   757,  771,  786,  801,  816,  832,  848,
      864,   881,  898,  915,  933,  951,  969,  988,
      1007, 1026, 1046, 1066, 1087, 1108, 1129, 1151,
      1173, 1196, 1219, 1243, 1267, 1292, 1317, 1343,
      1369, 1396, 1423, 1451, 1479, 1508, 1537, 1567,
      1597, 1628, 1660, 1692, 1725, 1759, 1793, 1828,
};
#if GFX_VERx10 == 120
// Gen12, single tile, TU4. See MhwVdboxVdencInterfaceG12X::
// AddVdencCmd1Cmd and AddVdencCmd2Cmd in Intel media-driver 25.2.3.
static const uint32_t vp9_mode_cost[2][30] = {
   {0,0,0x1a130b04,0x3f312922,0x7164584b,0x1a130b04,0x3f312922,0x7164584b,
    0,0,0,0,0x32000000,0x1f5e0000,0x1f5e0000,0x004b0000,
    0x3219194b,0x4b5e0026,0x7d7d0000,0x0c0c0c0c,0x0c0c0c0c,
    [21 ... 28]=0x10101010},
   {0,0,0x1a130b04,0x3f312922,0x7164584b,0x1a130b04,0x3f312922,0x7164584b,
    0x26191f,0x1e0b1e0b,0x19001e0b,0x19321f4b,0x4404001f,0x30900000,0x30900000,
    0x00260000,0x13194b26,0x3f5e0d5e,0x4e320f00,0x0c0c0c0c,0x0c0c0c0c,
    [21 ... 28]=0x10101010},
};
#else
static const uint32_t vp9_mode_cost[2][32] = {
   {
      0x05030200,0x0b090806,0x22180e04,0x4a40362c,
      0x72685e54,0x130e0903,0x27221d18,0x3c36312c,
      0x00000000,0x00000000,0x00000000,0x00000000,
      0x2a000000,0x00000000,0x00000000,0x00150000,
      0x10102f15,0x143a1e1e,0x00000000,0x05050505,
      0x0c0c0c0c,0x00000000,0x12121212,0x10101010,
      0x10101010,0x16161616,0x10101010,0x10101010,
      0x10101010,0x1a1a1a1a,0x00000000,0x00000000,
   },
   {
      0x05030200,0x0b090806,0x22180e04,0x4a40362c,
      0x72685e54,0x130e0903,0x27221d18,0x3c36312c,
      0x000a0306,0x1a061705,0x00001505,0x125c135c,
      0x3604040f,0x00000000,0x00000000,0x04150000,
      0x1b181715,0x19184429,0x00000000,0x05050505,
      0x0c0c0c0c,0x00000000,0x12121212,0x10101010,
      0x10101010,0x16161616,0x10101010,0x10101010,
      0x10101010,0x1a1a1a1a,0x00141414,0x00000000,
   },
};
#endif

// Profile 0, one tile, no HuC probability adaptation. PAK fills in the
// first partition size. Keep the syntax and HCP bit offsets together.
static unsigned vp9_batch(struct gpup_encoder *e, uintptr_t input, const VAEncPictureParameterBufferVP9 *v, unsigned ref) {
   unsigned q=v->luma_ac_qindex;
   bool key=!e->frame;
   unsigned w=e->w, h=e->h;
   if (!q || q>255 || w<256 || w>1920 || h<128 || h>1088 || w%16 || h%8 || ref>=8) return 0;
   VAEncPictureParameterBufferVP9 pic={.luma_ac_qindex=q};
   pic.pic_flags.bits.frame_type=!key;
   if (!vp9_pak_header(e->gpu.mem+VP9_BINS,VP9_PAK_BYTES,&pic)) return 0;
   vp9_defaults((void *)(e->gpu.mem+VP9_PROBS),key);
   struct rbsp hdr={0};
   // Frame marker, profile 0, show new frame, no error resilience.
   bits(&hdr,8,key?0x82:0x86);
   if (key) {
      bits(&hdr,24,0x498342); bits(&hdr,4,4); // Sync code, limited-range BT.709.
      bits(&hdr,16,w-1); bits(&hdr,16,h-1); bits(&hdr,1,0);
   } else {
      bits(&hdr,2,0); bits(&hdr,8,v->refresh_frame_flags);
      // LAST, GOLDEN and ALTREF all address the previous reconstruction.
      for (unsigned i=0;i<3;i++) bits(&hdr,4,ref<<1);
      bits(&hdr,3,4); // Size from LAST, same render size, normal MV precision.
      bits(&hdr,3,1); // Fixed EIGHTTAP interpolation.
   }
   bits(&hdr,4,4); // No probability refresh, parallel decoding, context 0.
   unsigned level=hdr.bits;
   bits(&hdr,6,0); bits(&hdr,3,0); bits(&hdr,2,3);
   unsigned delta=hdr.bits;
   // Update four reference deltas and two mode deltas to signed zero.
   for (unsigned i=0;i<6;i++) bits(&hdr,8,0x80);
   unsigned quant=hdr.bits;
   bits(&hdr,8,q); bits(&hdr,4,0);
   // A second tile column is legal only from eight superblocks onwards.
   if ((w+63)/64>=8) bits(&hdr,1,0);
   bits(&hdr,1,0);
   unsigned partition=hdr.bits;
   bits(&hdr,16,0);
   while (hdr.bits%8) bits(&hdr,1,0);
   uint32_t *storage=(void *)e->gpu.mem;
   struct bounds bounds={(uintptr_t)storage,e->gpu.span,NULL,input};
   uint32_t *dw=hcp_enc_begin(e,input,w,h,0,ENC_VP9);
   double lambda=(key?0.31:0.33)*vp9_ac[q]/8;
   unsigned rd=fmin(65535,4*lambda*lambda+0.5),sad=4*lambda+0.5;
   EMIT(VDENC_CMD1, c, memcpy(c.Values,vp9_mode_cost[!key],sizeof c.Values);
        if (GFX_VERx10 >= 125) c.Values[21]=rd|(sad<<16));
   EMIT(HCP_VP9_PIC_STATE, p,
        p.FrameWidth=w-1; p.FrameHeight=h-1; p.FrameType=!key;
        p.SelectableTXMode=p.HeaderInsertionEnable=p.FrameParallelDecodingModeEnable=1;
        p.LumaACQIndexDelta=q;
        // Starting with the second P frame the decoder consults the previous MV map.
        p.LastFrameType=e->frame>1;
        p.UsePrevinFindMVReferences=e->frame>1;
        if (!key) {
           p.VerticalScaleFactorforLAST=p.HorizontalScaleFactorforLAST=0x4000;
           p.VerticalScaleFactorforGOLDEN=p.HorizontalScaleFactorforGOLDEN=0x4000;
           p.VerticalScaleFactorforALTREF=p.HorizontalScaleFactorforALTREF=0x4000;
           p.LastFrameWidth=p.GoldenFrameWidth=p.AltrefFrameWidth=w-1;
           p.LastFrameHeight=p.GoldenFrameHeight=p.AltrefFrameHeight=h-1;
        }
        p.BitOffsetforLFLevel=level; p.BitOffsetforLFRefDelta=delta;
        p.BitOffsetforLFModeDelta=delta+32; p.BitOffsetforQIndex=quant;
        p.BitOffsetforFirstPartitionSize=partition);
   EMIT(HCP_VP9_SEGMENT_STATE, seg, (void)seg);
   uint32_t *cmd2=dw;
   EMIT(VDENC_CMD2, c, c.FrameWidthInPixelsMinusOne=w-1; c.FrameHeightInPixelsMinusOne=h-1;
        c.PictureType=!key; c.MaxQp=255; c.IntraRefreshMBSizeMinusOne=1;
        c.QPForSeg0=c.QPForSeg1=c.QPForSeg2=c.QPForSeg3=q;
        c.QPForSeg4=c.QPForSeg5=c.QPForSeg6=c.QPForSeg7=q;
        c.QpPrimeYAc=c.QpPrimeYDc=q; c.RdQpLambda=rd; c.SadQpLambda=sad);
#if GFX_VERx10 == 120
   _Static_assert(GENX(VDENC_CMD2_length)==51,"unexpected Gen12 VDEnc CMD2 layout");
   cmd2[2]=(cmd2[2]&0x8ff00000)|0x5aff3;
   cmd2[5]=0x80ac00; cmd2[6]=0x20080200; cmd2[7]=0x62003; cmd2[9]=0x43840000;
   cmd2[14]|=0x1f40000; cmd2[15]=0x138807d0; cmd2[16]=0xf00ff00; cmd2[17]=0x2710;
   cmd2[18]=0x80000; cmd2[19]=0x40; cmd2[22]=0x1f001f00; cmd2[23]=0x6a1a1f00;
   cmd2[28]=0x7d00fa0; cmd2[29]=0x2bc0bb8; cmd2[30]=0x32003e8; cmd2[31]=0x1f4012c;
   cmd2[32]=0x55220190; cmd2[33]=0x22552222; cmd2[34]=0x21225522;
#else
   // Xe_LPM+ VP9 TargetUsage 4 tuning in fields not named by gen125.
   // See EncodeVp9VdencConstSettingsXe_Lpm_Plus::SetVdencCmd2Settings.
   _Static_assert(GENX(VDENC_CMD2_length)==62,"unexpected VDEnc CMD2 layout");
   cmd2[2]|=3; cmd2[5]|=key?0xc0ac00:0xf0c0ac00;
   cmd2[6]|=0x20080200; cmd2[7]|=0x84003; cmd2[8]|=0xfffdccaa; cmd2[9]|=0x63ffff;
   cmd2[14]|=0x1f40000; cmd2[15]|=0x138807d0; cmd2[16]|=0xf00ff00; cmd2[17]|=0x3e8;
   cmd2[18]|=0x80000; cmd2[19]|=0x18000040; cmd2[28]|=0x7d00fa0; cmd2[29]|=0x2bc0bb8;
   cmd2[30]|=0x32003e8; cmd2[31]|=0x1f4012c; cmd2[32]|=0x55220190;
   cmd2[33]|=0x22552222; cmd2[34]|=0x225522; cmd2[51]|=0x22223502;
   cmd2[52]|=0x72d595b; cmd2[53]|=0xff000000; cmd2[54]|=0x44000000;
#endif
   unsigned words=(hdr.bits+31)/32;
   struct GENX(HCP_PAK_INSERT_OBJECT) obj={GENX(HCP_PAK_INSERT_OBJECT_header)};
   obj.DWordLength=words;
   obj.LastHeader=true;
   obj.DataBitsInLastDW=(hdr.bits-1)%32+1;
   obj.HeaderLengthExcludedFromSize=ACCUMULATE;
   assert(dw+2+words<=storage+VIDEO_WORDS);
   GENX(HCP_PAK_INSERT_OBJECT_pack)(&bounds,dw,&obj);
   dw+=2;
   memcpy(dw,hdr.data,words*4);
   dw+=words;

   // Xe LPM+ uses a 20-dword HCP_TILE_CODING with BE pipes and column count in DW1.
   const uint32_t tilecmd[20]={0x73950012,0x10001,0xc0000000,((w/8-1)<<16)|(h/8-1)};
   assert(dw+20<=storage+VIDEO_WORDS);
   memcpy(dw,tilecmd,sizeof tilecmd);dw+=20;
   EMIT(VDENC_WEIGHTSOFFSETS_STATE, a,
        a.WeightsForwardReference0=a.WeightsForwardReference1=a.WeightsForwardReference2=1;
        a.HEVCVP9WeightsBackwardReference0=1);
#if GFX_VERx10 == 120
   EMIT(VDENC_WALKER_STATE, a,
        a.TileWidth=w-1; a.TileHeight=h-1;
        a.NextSliceMBLCUStartXPosition=(w+63)/64; a.NextSliceMBStartYPosition=(h+63)/64);
#else
   EMIT(VDENC_HEVC_VP9_TILE_SLICE_STATE, t,
        t.TileWidth=w-1; t.TileHeight=h-1;
        t.StreaminOffsetEnable=t.RowStoreOffsetEnable=t.TileStreamoutOffsetEnable=t.LCUStreamOutOffsetEnable=1;
        t.TileCumulativeCUCountStreamoutOffsetEnable=1;
        t.TileSliceParam12=t.TileSliceParam16=t.TileSliceParam17=t.TileSliceParam18=0x3f;
        t.TileSliceParam11=2);
   EMIT(VDENC_WALKER_STATE, a, a.FirstSuperSlice=1;
        a.NextSliceMBLCUStartXPosition=(w+63)/64; a.NextSliceMBStartYPosition=(h+63)/64);
#endif
   return hcp_enc_finish(bounds,dw,ENC_VP9);
}
