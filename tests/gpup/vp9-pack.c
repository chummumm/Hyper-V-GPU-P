// SPDX-License-Identifier: MIT
// Offline check. Never opens a device or submits unverified commands.
#include "../../native/gpup/vp9_pak.h"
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
int main(void) {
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
   puts("VP9 PAK compressed header: 1 key, 8 predicted, refresh refused (offline)");
}
