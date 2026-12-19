// SPDX-License-Identifier: MIT
// Offline check. Never opens a device or submits unverified commands.
#include "../../native/gpup/driver.c"
#include <assert.h>
#include <stdio.h>
static unsigned bin(const uint8_t *data, unsigned i) {
   return (data[i/2] >> (4*(i%2))) & 15;
}
static unsigned check(const uint8_t *data) {
   unsigned count=0;
   for (unsigned i=0;i<2*VP9_PAK_BYTES;i++) {
      unsigned v=bin(data,i);
      if (i<3) assert(v==11);
      else if (i<27) assert(v==((i&1)?7:0));
      else if (i<3199) assert(v==((i-27)%793?0:3));
      else if (i<3205) assert(v==((i&1)?7:0));
      else if (i>=4033) assert(!v);
      else assert(v==0 || v==7 || (i==3271 && v==3));
      count+=!!v;
   }
   return count;
}
static void test_batch(unsigned w, unsigned h) {
   struct gpup_encoder e={.w=w,.h=h};
   e.gpu.span=encoder_layout(&e,ENC_VP9,false);
   e.gpu.mem=aligned_alloc(UNIT,e.gpu.span);
   assert(e.gpu.mem);
   uintptr_t input=(uintptr_t)e.gpu.mem+ENC_SOURCE;
   VAEncPictureParameterBufferVP9 pic={.refresh_frame_flags=1};
   const unsigned q[]={1,96,255,140};
   for (unsigned i=0;i<4;i++) {
      e.frame=i;
      e.linear_input=i&1;
      pic.luma_ac_qindex=q[i];
      unsigned words=vp9_batch(&e,input,&pic,0);
      assert(words && words<VIDEO_WORDS);
      assert(check(e.gpu.mem+VP9_BINS)==(i?206u:22u));
      const uint32_t *cmd=(const void *)e.gpu.mem;
      unsigned headers=0, tiles=0, pictures=0;
      for (unsigned k=0;k<words;) {
         uint32_t op=cmd[k];
         unsigned length=op>>29?(op&0xfff)+2:(op&63)+2;
         if ((op>>16)==0x6800) length=1; // MFX_WAIT
         assert(length<=words-k);
         if ((op>>16)==0x73b0) {
            assert(length==GFX125_HCP_VP9_PIC_STATE_length);
            assert(cmd[k+1]==((h-1)<<16 | (w-1)));
            assert((cmd[k+2]&1)==!!i);
            assert(((cmd[k+2]>>10)&1)==(i>1));
            assert(((cmd[k+2]>>13)&1)==(i>1));
            pictures++;
         } else if ((op>>16)==0x73a2) {
            assert(length>=3 && (cmd[k+2]&255)==(i?0x86:0x82));
            headers++;
         } else if ((op>>16)==0x7395) {
            assert(length==20 && cmd[k+1]==0x10001 && cmd[k+2]==0xc0000000);
            assert(cmd[k+3]==((w/8-1)<<16 | (h/8-1)));
            tiles++;
         }
         k+=length;
      }
      assert(tiles==1 && pictures==1 && headers==1);
   }
   pic.luma_ac_qindex=0;
   assert(!vp9_batch(&e,input,&pic,0));
   pic.luma_ac_qindex=1;
   assert(!vp9_batch(&e,input,&pic,8));
   free(e.gpu.mem);
}

static void test_rate(void) {
   struct frame_rate r={.active=true,.cbr=true,.vp9=true,.bps=800000,
                        .num=30,.den=1,.window=1000,.lo=1,.hi=255};
   uint8_t data[64]={0};
   VACodedBufferSegment seg={.buf=data,.size=12};
   unsigned q=rate_target_qp(&r,640,384);
   assert(q>51 && q<255);
   rate_finish(&r,q,false,&seg,sizeof data);
   assert(seg.size==12 && !data[12] && r.last_qp==q);
   assert(rate_target_qp(&r,640,384)<q);
   VAConfigAttrib cap={.type=VAConfigAttribRateControl};
   struct session s={.can_decode=true,.can_encode=true,.packets=&gfx125_packets};
   struct VADriverContext context={.pDriverData=&s};
   assert(!attrs(&context,VAProfileVP9Profile0,VAEntrypointEncSliceLP,&cap,1));
   assert(cap.value==(VA_RC_CQP|VA_RC_CBR));
   VAEntrypoint list[2];
   int n;
   assert(!entry(&context,VAProfileVP9Profile2,list,&n) && n==1 && list[0]==VAEntrypointVLD);
}

int main(void) {
   test_batch(256,128);
   test_batch(640,384);
   test_batch(1280,720);
   test_batch(1920,1080);
   test_batch(1920,1088);
   test_rate();
   uint8_t data[VP9_PAK_BYTES+1];
   VAEncPictureParameterBufferVP9 p={.luma_ac_qindex=110};
   memset(data,0x5a,sizeof data);
   assert(!vp9_pak_header(data,VP9_PAK_BYTES-1,&p) && data[0]==0x5a);
   assert(vp9_pak_header(data,sizeof data,&p) && check(data)==22);
   p.pic_flags.bits.frame_type=1;
   for (unsigned v=0;v<8;v++) {
      p.pic_flags.bits.mcomp_filter_type=(v&1)?4:0;
      p.pic_flags.bits.allow_high_precision_mv=(v>>1)&1;
      p.ref_flags.bits.ref_arf_sign_bias=(v>>2)&1;
      assert(vp9_pak_header(data,VP9_PAK_BYTES,&p));
      assert(check(data)==206u+8*(v&1)+4*((v>>1)&1)+(v>>2));
      assert(bin(data,3247)==((v&1)?7u:0u));
      assert(bin(data,4025)==((v&2)?7u:0u));
      assert(bin(data,3271)==((v&4)?3u:0u));
      assert(data[VP9_PAK_BYTES]==0x5a);
   }
   p.pic_flags.bits.refresh_frame_context=1;
   assert(!vp9_pak_header(data,sizeof data,&p));
   puts("VP9 offline batch, rate feedback and static PAK headers passed");
}
