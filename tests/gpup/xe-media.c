// SPDX-License-Identifier: MIT
// No device fd. Build packets into guest memory only, never submit test data.
#include "../../native/gpup/driver.c"

static unsigned batches, queries;
static const uint32_t *find_packet(const void *memory, unsigned words, unsigned opcode, unsigned length) {
   const uint32_t *p = memory;
   assert(words && words <= VIDEO_WORDS);
   for (unsigned i=0; i<words; ++i) {
      if (p[i] >> 16 != opcode) continue;
      assert((p[i] & 0xfff)+2 == length && length <= words-i);
      return &p[i];
   }
   assert(!"missing command");
   return NULL;
}

static void caps(struct session *s) {
   struct VADriverContext c = {.pDriverData=s};
   for (unsigned mask=0; mask<8; ++mask) {
      s->can_decode = mask & 1;
      s->can_encode = mask & 2;
      s->can_process = mask & 4;
      VAProfile list[PROFILES];
      int count;
      assert(!profiles(&c,list,&count));
      int encoders = 3 + !!s->packets->encode_av1 + !!s->packets->encode_vp9;
      assert(!check_entry(&c,VAProfileVP9Profile0,VAEntrypointEncSliceLP) ==
             (s->can_encode && s->hw->family->platform!=GPUP_LNL));
      assert(!check_entry(&c,VAProfileAV1Profile0,VAEntrypointEncSliceLP) ==
             (s->can_encode && s->hw->family->verx10>=125));
      bool vvc = s->hw->family->verx10 >= 200 && s->hw->family->platform!=GPUP_WCL;
      assert(!check_entry(&c,VAProfileVVCMain10,VAEntrypointVLD) == (vvc && s->can_decode));
      assert(check_entry(&c,VAProfileVVCMain10,VAEntrypointEncSliceLP));
      assert(count == (s->can_decode ? 8 + vvc : s->can_encode ? encoders : 0) + s->can_process);
      for (int i=0;i<count;i++) {
         VAEntrypoint e[2];
         int n;
         assert(!entry(&c,list[i],e,&n) && n && n<=2);
         for (int j=0;j<n;j++) {
            VAConfigID kind;
            assert(!attrs(&c,list[i],e[j],NULL,0));
            assert(!config_kind(&c,list[i],e[j],NULL,0,&kind));
            if (e[j]==VAEntrypointVLD) assert(s->can_decode);
            if (e[j]==VAEntrypointVideoProc) assert(s->can_process);
            if (e[j]==VAEntrypointEncSliceLP) assert(s->can_encode);
            ++queries;
         }
      }
      bool av1 = s->can_encode && s->hw->family->verx10 >= 125;
      assert((attrs(&c,VAProfileAV1Profile0,VAEntrypointEncSliceLP,NULL,0)==0)==av1);
   }
}

static void check_encode(struct session *s, enum enc_codec codec, bool ten, unsigned w, unsigned h) {
   struct gpup_encoder e = {.w=w,.h=h,.gop=120,.qp=26,.packets=s->packets};
   e.gpu.span = encoder_layout(&e,codec,ten);
   assert(e.gpu.span <= s->gpu.span);
   e.gpu.mem = s->gpu.mem;
   e.gpu.hw = s->hw;
   e.source_size = e.surface;
   uintptr_t in = (uintptr_t)e.gpu.mem + ENC_SOURCE;
   bool lp = s->hw->family->verx10 == 120;
   for (unsigned frame=0; frame<3; ++frame) {
      e.frame = frame;
      e.qp = (unsigned[]){10,26,51}[frame];
      memset(e.gpu.mem,0xa5,VIDEO_MARKER);
      unsigned words = 0;
      switch (codec) {
      case ENC_AVC:
         words = e.packets->encode_avc(&e,in);
         break;
      case ENC_HEVC: {
         struct hevc_request r={.slice_bits=24};
         r.seq.pic_width_in_luma_samples=w;
         r.seq.pic_height_in_luma_samples=h;
         r.seq.seq_fields.bits.bit_depth_luma_minus8=ten?2:0;
         r.pic.pic_fields.bits.idr_pic_flag=!frame;
         r.pic.pic_init_qp=e.qp;
         r.slice.max_num_merge_cand=5;
         r.slice.slice_type=frame?0:2;
         words = e.packets->encode_hevc(&e,in,&r);
         break;
      }
      case ENC_VP9: {
         VAEncPictureParameterBufferVP9 p={.luma_ac_qindex=frame?120:90,.refresh_frame_flags=1};
         words = e.packets->encode_vp9(&e,in,&p,0);
         break;
      }
      case ENC_AV1: {
         struct av1_enc_request r={.header_len=12,.header={0x1a}};
         r.pic.frame_width_minus_1=w-1;
         r.pic.frame_height_minus_1=h-1;
         r.pic.base_qindex=frame?120:90;
         r.pic.picture_flags.bits.frame_type=!!frame;
         r.pic.primary_ref_frame=frame?0:7;
         r.pic.order_hint=frame;
         r.pic.ref_frame_ctrl_l0.value=frame?1:0;
         words = e.packets->encode_av1(&e,in,&r,ten);
         break;
      }
      }
      find_packet(e.gpu.mem,words,0x7084,lp?71:89);
      find_packet(e.gpu.mem,words,0x7087,lp?27:3);
      if (codec!=ENC_AVC) find_packet(e.gpu.mem,words,0x7089,lp?51:62);
      if (codec==ENC_AV1) find_packet(e.gpu.mem,words,0x7182,s->hw->family->verx10==125?212:215);
      assert(e.gpu.mem[VIDEO_MARKER-1]==0xa5);
      batches++;
   }
}

static void check_decode(struct session *s, bool ten) {
   s->ns = s->nd = s->target = s->dec.depth = 1;
   s->width=1280; s->height=720;
   s->tenbit=ten;
   s->stride=UNIT*4;
   s->pitch=1280*(1+ten);
   s->uv=736;
   s->frames[1].addr=0x200000000ull;
   s->sl[0]=1; s->input[0]=2;
   uint8_t bytes[64]={5};
   s->b[2].data=bytes; s->b[2].bytes=sizeof bytes;
   if (!ten) {
      VAPictureParameterBufferH264 p={.picture_width_in_mbs_minus1=79,.picture_height_in_mbs_minus1=44};
      p.CurrPic.picture_id=1;
      p.ReferenceFrames[0].flags=VA_PICTURE_H264_INVALID;
      p.seq_fields.bits.chroma_format_idc=1;
      p.seq_fields.bits.frame_mbs_only_flag=1;
      VAIQMatrixBufferH264 q={0};
      VASliceParameterBufferH264 part={.slice_type=2,.slice_data_size=64};
      s->b[1].data=(void *)&part;
      unsigned words=s->packets->decode_avc(s,&p,&q,&part);
      assert(words && words<VIDEO_WORDS);
      batches++;
   }
   VAPictureParameterBufferHEVC hevc={.pic_width_in_luma_samples=1280,.pic_height_in_luma_samples=720};
   hevc.CurrPic.picture_id=1;
   hevc.bit_depth_luma_minus8=hevc.bit_depth_chroma_minus8=ten?2:0;
   hevc.pic_fields.bits.chroma_format_idc=1;
   hevc.log2_diff_max_min_luma_coding_block_size=3;
   VASliceParameterBufferHEVC slice={.slice_data_size=64,.slice_data_byte_offset=2};
   slice.LongSliceFlags.fields.slice_type=2;
   slice.LongSliceFlags.fields.LastSliceOfPic=1;
   s->b[1].data=(void *)&slice;
   unsigned words=s->packets->decode_hevc(s,&hevc,&slice);
   assert(words && words<VIDEO_WORDS);
   VADecPictureParameterBufferVP9 vp9={.frame_width=1280,.frame_height=720,.profile=ten?2:0,
      .bit_depth=ten?10:8,.first_partition_size=8,.frame_header_length_in_bytes=4};
   vp9.pic_fields.bits.subsampling_x=vp9.pic_fields.bits.subsampling_y=1;
   VASliceParameterBufferVP9 segment={.slice_data_size=64};
   words=s->packets->decode_vp9(s,&vp9,&segment);
   assert(words && words<VIDEO_WORDS);
   VADecPictureParameterBufferAV1 av1={.frame_width_minus1=1279,.frame_height_minus1=719,
      .current_frame=1,.bit_depth_idx=ten,.primary_ref_frame=7,.tile_cols=1,.tile_rows=1};
   av1.seq_info_fields.fields.subsampling_x=av1.seq_info_fields.fields.subsampling_y=1;
   VASliceParameterBufferAV1 tile={.slice_data_size=64};
   words=s->packets->decode_av1(s,&av1,&tile);
   unsigned ver=s->hw->family->verx10;
   find_packet(s->gpu.mem,words,0x7182,ver==120?188:ver==125?212:215);
   batches+=3;
   s->b[1].data=s->b[2].data=NULL;
}

static void layout(unsigned ver) {
   unsigned pitch=384;
   bool seen[384*64]={0};
   for (unsigned y=0;y<64;y++) for (unsigned x=0;x<pitch;x++) {
      unsigned pos=gpup_tiled_byte(ver,pitch,x,y);
      assert(pos<sizeof seen && !seen[pos] && pos%16==x%16);
      seen[pos]=true;
   }
   assert(gpup_tiled_byte(ver,pitch,16,0)==(ver==120?512:64));
   assert(gpup_video_modifier(ver)==(ver==120?I915_FORMAT_MOD_Y_TILED:I915_FORMAT_MOD_4_TILED));
}

int main(void) {
   struct session *s=calloc(1,sizeof *s);
   assert(s);
   s->gpu.span=160*1024*1024;
   s->gpu.mem=aligned_alloc(UNIT,s->gpu.span);
   assert(s->gpu.mem);
   unsigned seen=0;
   for (unsigned i=0;i<sizeof gpup_devices/sizeof *gpup_devices;i++) {
      s->hw=&gpup_devices[i];
      unsigned ver=s->hw->family->verx10;
      s->packets=packets_for(s->hw->family->video);
      assert(s->packets && !!s->packets->encode_av1==(ver>=125));
      assert(!!s->packets->encode_vp9==(ver!=200));
      caps(s);
      unsigned bit=1u<<s->hw->family->video;
      if (seen&bit) continue;
      seen|=bit;
      layout(ver);
      for (unsigned ten=0;ten<2;ten++) {
         check_decode(s,ten);
         for (unsigned j=0;j<3;j++) {
            unsigned w=(unsigned[]){256,1280,3840}[j], h=(unsigned[]){128,720,2160}[j];
            if (!ten) {
               check_encode(s,ENC_AVC,false,w,h);
               if (w<=1920 && s->packets->encode_vp9) check_encode(s,ENC_VP9,false,w,h);
            }
            check_encode(s,ENC_HEVC,ten,w,h);
            if (s->packets->encode_av1) check_encode(s,ENC_AV1,ten,w,h);
         }
      }
   }
   assert(seen==62);
   free(s->gpu.mem);
   free(s);
   printf("Xe media: 5 packet layouts, %u VA queries, %u offline batches\n",queries,batches);
   return 0;
}
