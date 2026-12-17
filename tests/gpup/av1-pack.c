// SPDX-License-Identifier: MIT
// Build both frame types without opening a device. Exercise address and bit-range assertions.
#include "../../native/gpup/driver.c"

static uint64_t packed_address(const uint32_t *w) {
   return w[0] | ((uint64_t)w[1]<<32);
}

static void verify_refs(const struct gpup_encoder *e, unsigned words) {
   const uint32_t *p=(const void *)e->gpu.mem;
   const uint32_t opcode=(3u<<29)|(2u<<27)|(3u<<23)|(2u<<16)|(GFX125_AVP_PIPE_BUF_ADDR_STATE_length-2);
   uintptr_t dpb=(uintptr_t)e->gpu.mem+ENC_SOURCE+e->surface;
   uintptr_t mv=dpb+3*(e->surface+e->ds_size);
   bool golden=e->frame>=2;
   unsigned prev=(e->frame+2)%3, older=(e->frame+1)%3;
   unsigned count=0;
   for (unsigned i=0;i+GFX125_AVP_PIPE_BUF_ADDR_STATE_length<=words;i++) {
      if (p[i]!=opcode) continue;
      count++;
      for (unsigned j=0;j<8;j++) {
         unsigned slot=!e->frame || !j ? e->frame%3 : golden && j==4 ? older : prev;
         assert(packed_address(p+i+1+2*j)==dpb+slot*e->surface);
         assert(packed_address(p+i+39+2*j)==mv+slot*e->mv_size);
      }
   }
   assert(count==1);
   count=0;
   const uint32_t vdenc=(3u<<29)|(2u<<27)|(1u<<23)|(4u<<16)|(GFX125_VDENC_PIPE_BUF_ADDR_STATE_length-2);
   uintptr_t ds=dpb+3*e->surface, ds8=mv+3*e->mv_size;
   for (unsigned i=0;i+GFX125_VDENC_PIPE_BUF_ADDR_STATE_length<=words;i++) {
      if (p[i]!=vdenc) continue;
      count++;
      for (unsigned j=0;j<3;j++) {
         assert(packed_address(p+i+1+3*j)==ds8+(j==1 && golden?older:prev)*e->ds8_size);
         assert(packed_address(p+i+37+3*j)==ds+(j==1 && golden?older:prev)*e->ds_size);
      }
      for (unsigned j=0;j<4;j++)
         assert(packed_address(p+i+22+3*j)==dpb+(j==1 && golden?older:prev)*e->surface);
      assert(packed_address(p+i+19)==mv+prev*e->mv_size);
      assert(packed_address(p+i+86)==ds+prev*e->ds_size);
   }
   assert(count==1);
   count=0;
   const uint32_t pic=(3u<<29)|(2u<<27)|(3u<<23)|(48u<<16)|(GFX125_AVP_PIC_STATE_length-2);
   const uint32_t wt=(3u<<29)|(2u<<27)|(1u<<23)|(8u<<16)|(GFX125_VDENC_WEIGHTSOFFSETS_STATE_length-2);
   const uint32_t pipe=(3u<<29)|(2u<<27)|(1u<<23)|(GFX125_VDENC_PIPE_MODE_SELECT_length-2);
   unsigned weights=0, windows=0;
   for (unsigned i=0;i<words;i++) {
      if (p[i]==pipe) {
         assert(i+GFX125_VDENC_PIPE_MODE_SELECT_length<=words);
         assert(p[i+2]==0x00260329 && !p[i+3]);
         windows++;
      }
      if (p[i]==pic) {
         assert(i+GFX125_AVP_PIC_STATE_length<=words && p[i+63]==0xc0000034u);
         count++;
      }
      if (p[i]==wt) {
         assert(i+GFX125_VDENC_WEIGHTSOFFSETS_STATE_length<=words);
         for (unsigned j=1;j<7;j++) assert(p[i+j]==0x00010001u);
         weights++;
      }
   }
   assert(count==1 && weights==1 && windows==1);
   count=0;
   const uint32_t cmd=(3u<<29)|(2u<<27)|(1u<<23)|(9u<<16)|(GFX125_VDENC_CMD2_length-2);
   for (unsigned i=0;i+GFX125_VDENC_CMD2_length<=words;i++) {
      if (p[i]!=cmd) continue;
      count++;
      assert(((p[i+2]>>20)&3)==!!e->frame);
      assert(p[i+7]==(golden?0x64003:0xe4003) && p[i+8]==(e->frame?0xfffdccaa:0));
      assert(((p[i+5]>>24)&15)==golden);
      assert(((p[i+61]>>8)&7)==(golden?4:1));
      assert(p[i+9]==(e->frame?0x63ffff:0x630000));
      assert(p[i+51]==0x22223552 && p[i+52]==0x72d595b);
      assert(p[i+53]==0xff000000 && p[i+54]==0x44000000);
   }
   assert(count==1);
}

static void test_qindex(void) {
   struct av1_enc_request r={.header_len=4};
   r.pic.base_qindex=128;
   for (unsigned offset=16;offset<=24;offset++) {
      r.pic.bit_offset_qindex=offset;
      unsigned shift=24-offset, mask=255u<<shift;
      unsigned word=(0xa55au & ~mask) | (128u<<shift);
      r.header[2]=word>>8;
      r.header[3]=word;
      assert(!av1_set_qindex(&r,0) && !av1_set_qindex(&r,256));
      for (unsigned q=1;q<256;q++) {
         assert(av1_set_qindex(&r,q) && r.pic.base_qindex==q);
         assert(((unsigned)r.header[2]<<8 | r.header[3])==((word & ~mask) | (q<<shift)));
      }
      r.pic.base_qindex=128;
      assert(!av1_set_qindex(&r,1));
   }
   r.pic.bit_offset_qindex=UINT32_MAX;
   assert(!av1_set_qindex(&r,1));
   r.pic.bit_offset_qindex=25;
   assert(!av1_set_qindex(&r,1));
}

static void test_combined(void) {
   struct av1_enc_request r={.header_len=6,.header={0x32}};
   r.seq.seq_fields.bits.enable_cdef=1;
   VAEncPictureParameterBufferAV1 *p=&r.pic;
   p->frame_width_minus_1=1279;
   p->frame_height_minus_1=719;
   p->picture_flags.bits.enable_frame_obu=1;
   p->refresh_frame_flags=255;
   p->tile_cols=p->tile_rows=1;
   p->base_qindex=110;
   assert(av1_frame_obu(&r) && av1_set_qindex(&r,90));
   p->picture_flags.bits.enable_frame_obu=1;
   p->picture_flags.bits.frame_type=1;
   p->refresh_frame_flags=1;
   p->segments.seg_flags.bits.segmentation_enabled=1;
   p->segments.seg_flags.bits.segmentation_update_map=1;
   p->segments.segment_number=2;
   r.seg_map_size=1;
   assert(!av1_frame_obu(&r));
   r.seg_map_size=80*48;
   p->segments.feature_mask[1]=2;
   assert(!av1_frame_obu(&r));
   p->segments.feature_mask[1]=1;
   assert(av1_frame_obu(&r) && av1_set_qindex(&r,111));
}

static void test_rate(void) {
   for (unsigned av1=0; av1<2; av1++) {
      struct frame_rate rate={.active=true,.cbr=true,.av1=av1,.bps=24000,
                              .num=30,.den=1,.window=1000,.lo=10,.hi=51};
      uint8_t data[160]={0};
      VACodedBufferSegment seg={.buf=data,.size=150};
      rate_finish(&rate,26,true,&seg,sizeof data);
      assert(seg.size==150);
      seg.size=10;
      rate_finish(&rate,26,false,&seg,sizeof data);
      assert(seg.size==50 && data[10]==(av1?0x7a:0) && data[49]==(av1?0:128));
      data[25]=0x55;
      seg.size=10;
      rate_finish(&rate,26,false,&seg,25);
      assert(seg.size==25 && data[25]==0x55);
      rate.no_stuffing=true;
      seg.size=10;
      rate_finish(&rate,26,false,&seg,sizeof data);
      assert(seg.size==10);
   }
}

// Chromium allocates 64-aligned reconstructions before importing the visible
// GBM frame. A regular file is sufficient for descriptor validation here.
// No GPU work is submitted and neither plane is mapped.
static void test_av1_import(void) {
   struct session *s=calloc(1,sizeof *s);
   assert(s && !pthread_mutex_init(&s->lock,NULL));
   for (unsigned i=1;i<=MAX_SURFACES;i++) s->destinations[i].fd=-1;
   struct VADriverContext ctx={.pDriverData=s};
   VASurfaceID ids[2]={0};
   VAImage image;
   assert(!surfaces(&ctx,VA_RT_FORMAT_YUV420,1280,768,ids,1,NULL,0));
   assert(derive_image(&ctx,ids[0],&image)==VA_STATUS_ERROR_OPERATION_FAILED);
   assert(derive_image(&ctx,VA_INVALID_SURFACE,&image)==VA_STATUS_ERROR_INVALID_SURFACE);
   char path[]="./av1-input-XXXXXX";
   int fd=mkstemp(path);
   assert(fd>=0 && !unlink(path));
   unsigned size=align_to(1280*(736+384),UNIT);
   assert(!ftruncate(fd,size));
   uintptr_t handle=fd;
   VASurfaceAttribExternalBuffers d={
      .pixel_format=VA_FOURCC_NV12,.width=1280,.height=720,.data_size=size,
      .num_planes=2,.pitches={1280,1280},.offsets={0,1280*736},
      .num_buffers=1,.buffers=&handle,
   };
   VASurfaceAttrib attrs[]={
      {.type=VASurfaceAttribMemoryType,
       .value={.type=VAGenericValueTypeInteger,.value.i=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME}},
      {.type=VASurfaceAttribExternalBufferDescriptor,
       .value={.type=VAGenericValueTypePointer,.value.p=&d}},
   };
   s->enc.active=true;
   s->enc.width=1280;
   s->enc.height=768;
   assert(surfaces(&ctx,VA_RT_FORMAT_YUV420,1280,720,ids+1,1,attrs,2)==VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE);
   s->enc.av1=true;
   assert(surfaces(&ctx,VA_RT_FORMAT_YUV420,1280,640,ids+1,1,attrs,2)==VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE);
   d.offsets[1]-=1280;
   assert(surfaces(&ctx,VA_RT_FORMAT_YUV420,1280,720,ids+1,1,attrs,2)==VA_STATUS_ERROR_INVALID_PARAMETER);
   d.offsets[1]+=1280;
   assert(!surfaces(&ctx,VA_RT_FORMAT_YUV420,1280,720,ids+1,1,attrs,2));
   close(fd);
   assert(!begin(&ctx,ENCODE_CTX,ids[1]) && s->enc.external);
   assert(s->views[ids[1]].layout.height==720 && s->height==768);
   // The client may start decoding before dropping the encoder pool.
   struct active_config cfg={.kind=AV1_CONFIG,.attrs={{VAConfigAttribRTFormat,VA_RT_FORMAT_YUV420}}};
   select_decode_layout(s,&cfg,1280,720);
   assert(s->height==720 && !s->tenbit && s->views[ids[0]].layout.height==768);
   s->valid[ids[0]]=true;
   assert(!decode_reference(s,ids[0]));
   cfg.attrs[0].value=VA_RT_FORMAT_YUV420_10;
   select_decode_layout(s,&cfg,1280,720);
   assert(s->tenbit && !s->views[ids[1]].layout.tenbit);
   assert(!drop_surfaces(&ctx,ids,2));
   assert(derive_image(&ctx,ids[0],&image)==VA_STATUS_ERROR_INVALID_SURFACE);
   pthread_mutex_destroy(&s->lock);
   free(s);
}

int main(void) {
   test_av1_import();
   test_combined();
   test_rate();
   test_qindex();
   struct gpup_encoder e={.ds_size=UNIT*16,.ds8_size=UNIT*8,.mv_size=UNIT*64,
      .ds_w=960,.ds_h=576,.ds_pitch=1024,.ds8_pitch=512,.uv=2176};
   e.gpu.span=160*1024*1024;
   e.gpu.mem=aligned_alloc(UNIT,e.gpu.span);
   assert(e.gpu.mem);
   struct av1_enc_request r={.header_len=12,.header={0x1a}};
   r.pic.frame_width_minus_1=3839;
   r.pic.frame_height_minus_1=2159;
   for (unsigned depth=0;depth<2;depth++) {
      e.pitch=3840*(1+depth);
      e.surface=align_to(e.pitch*(e.uv+1088),UNIT);
      for (unsigned frame=0;frame<8;frame++) {
         e.frame=frame;
         r.pic.picture_flags.bits.frame_type=!!frame;
         memset(r.pic.ref_frame_idx, frame && !(frame&1), sizeof r.pic.ref_frame_idx);
         r.pic.ref_frame_ctrl_l0.value=frame>=2?0x21:frame?1:0;
         if (frame>=2) r.pic.ref_frame_idx[3]=!r.pic.ref_frame_idx[0];
         r.pic.primary_ref_frame=frame?r.pic.ref_frame_idx[0]:7;
         r.pic.order_hint=frame;
         for (unsigned q=1;q<256;q++) {
            r.pic.base_qindex=q;
            unsigned n=av1_batch(&e,(uintptr_t)e.gpu.mem+ENC_SOURCE,&r,depth);
            assert(n>0 && n<=VIDEO_WORDS);
            verify_refs(&e,n);
         }
      }
   }
   free(e.gpu.mem);
   uint8_t data[18]={0x1a};
   assert(!av1_finish_tile(data,18,&r));
   data[12]=0x22;
   assert(!av1_finish_tile(data,17,&r));
   assert(!av1_finish_tile(data,ENC_OUTPUT,&r));
   assert(av1_finish_tile(data,18,&r) && !memcmp(data+13,"\x81\x80\x80\0",4));
   assert(av1_finish_tile(data,17+16384,&r) && !memcmp(data+13,"\x80\x80\x81\0",4));
   puts("AV1 pack batches=4080 sizes=5 qindex=2295");
   return 0;
}
