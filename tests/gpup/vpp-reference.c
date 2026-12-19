// SPDX-License-Identifier: MIT
// Execute the exact OpenCL C VPP source as portable C with a scalar lane.
// The reference memory layout is independent of the shader's address math.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../native/gpup/media_layout.h"

typedef unsigned char uchar;
typedef unsigned uint;
typedef unsigned long ulong;
static unsigned lane;
static inline float clamp(float f,float lo,float hi) { return fmaxf(lo,fminf(f,hi)); }
static inline float mix(float a,float b,float t) { return a+t*(b-a); }
#define get_global_id(dim) (lane)
#define __global
#define GPUP_HOST_REFERENCE
#define native_exp2 exp2f
#define native_log2 log2f
#define fmax fmaxf
#define sqrt sqrtf
#include "../../native/gpup/vpp.cl"
#undef sqrt
#undef fmax

#ifdef GPUP_Y
enum { VER=120 };
#else
enum { VER=200 };
#endif

enum { PITCH=512, ROWS=128, UV=PITCH*ROWS, BYTES=UV+PITCH*64 };
static uint8_t src[BYTES], dst[BYTES+256], atlas[4*16*16];
static unsigned count;

static uint8_t *at(uint8_t *pixels, unsigned x,unsigned y,unsigned ten,unsigned uv) {
   return pixels+(uv?UV:0)+gpup_tiled_byte(VER,PITCH,x<<ten,y);
}

static void write_at(unsigned x,unsigned y,unsigned ten,unsigned uv,unsigned value) {
   uint8_t *a=at(src,x,y,ten,uv);
   a[0]=ten?value<<6:value;
   if (ten) a[1]=value>>2;
}

static int read_at(unsigned x,unsigned y,unsigned ten,unsigned uv) {
   uint8_t *a=at(dst,x,y,ten,uv);
   if (ten) assert(!(a[0]&63));
   return ten?(a[1]<<2)+(a[0]>>6):a[0];
}

static void run(struct gpup_vpp v, unsigned w, unsigned h) {
   assert(w<=256 && h<=128 && !(w%2) && !(h%2));
   memset(dst,0x9d,sizeof dst);
   v.in_uv=v.out_uv=UV;
   v.in_pitch=v.out_pitch=PITCH;
   v.atlas_lo=(uint32_t)(uintptr_t)atlas;
   v.atlas_hi=(uintptr_t)atlas>>32;
   v.caption_width=v.caption_height=16;
   v.caption_pitch=64;
   uintptr_t p=(uintptr_t)&v;
   for (lane=0;lane<((w*h*5/4+255)&~255u);lane++)
      gpup_vpp_stage(src,dst,w,h,p,p>>32);
   for (unsigned i=BYTES;i<sizeof dst;i++) assert(dst[i]==0x9d);
   count++;
}

static void transform(void) {
   const unsigned w=190,h=102;
   for (unsigned ten=0;ten<2;ten++) {
      for (unsigned uv=0;uv<2;uv++) {
         for (unsigned y=0;y<(h>>uv);y++)
            for (unsigned x=0;x<w;x++)
               write_at(x,y,ten,uv,(x*67+y*13+uv*179)%(ten?1024:256));
      }
      for (unsigned rot=0;rot<4;rot++) for (unsigned mirror=0;mirror<3;mirror++) {
         unsigned dw=(rot&1)?h:w,dh=(rot&1)?w:h;
         // A smaller crop fits the rotated dimensions and leaves a border.
         unsigned cw=112,ch=72;
         dw=(rot&1)?ch:cw;
         dh=(rot&1)?cw:ch;
         run((struct gpup_vpp){.x=30,.y=6,.width=cw,.height=ch,.in_10=ten,.out_10=ten,
                               .rotation=rot,.mirror=mirror},dw,dh);
         for (unsigned uv=0;uv<2;uv++) {
            unsigned sw=cw>>uv,sh=ch>>uv;
            for (unsigned y=0;y<(dh>>uv);y++) for (unsigned x=0;x<dw;x++) {
               unsigned a=mirror==1 ? ((dw>>uv)-1-(x>>uv)) : x>>uv;
               unsigned b=mirror==2 ? ((dh>>uv)-1-y) : y;
               unsigned ix[]={a,b,sw-1-a,sw-1-b};
               unsigned iy[]={b,sh-1-a,sh-1-b,a};
               unsigned sx=30+(ix[rot]<<uv)+(uv?(x&1):0),sy=(6>>uv)+iy[rot];
               int expected=(sx*67+sy*13+uv*179)%(ten?1024:256);
               assert(read_at(x,y,ten,uv)==expected);
            }
         }
      }
      run((struct gpup_vpp){.width=w,.height=h,.in_10=ten,.out_10=ten,.linear=1},w,h);
      for (unsigned uv=0;uv<2;uv++) {
         for (unsigned y=0;y<(h>>uv);y++) for (unsigned x=0;x<w;x++)
            assert(!memcmp(at(src,x,y,ten,uv),at(dst,x,y,ten,uv),1u<<ten));
      }
      run((struct gpup_vpp){.width=w,.height=h,.in_10=ten,.out_10=ten,.extend=1},192,112);
      assert(!memcmp(at(dst,191,111,ten,0),at(src,189,101,ten,0),1u<<ten));
      assert(!memcmp(at(dst,190,55,ten,1),at(src,188,50,ten,1),1u<<ten));
      assert(!memcmp(at(dst,191,55,ten,1),at(src,189,50,ten,1),1u<<ten));
   }
}

static void color(void) {
   struct gpup_vpp plan={.width=64,.height=32,.in_10=1,.linear=1};
   for (unsigned uv=0;uv<2;uv++) for (unsigned y=0;y<(32u>>uv);y++)
      for (unsigned x=0;x<64;x++) write_at(x,y,1,uv,uv?512:64+x*13);
   run(plan,32,16);
   for (unsigned x=0;x<32;x++) assert(read_at(x,0,0,0)==(int)(16+(x*26+8)/4));
   for (unsigned conversion=VIDEO_PQ709;conversion<VIDEO_COLORS;conversion++) {
      plan.conversion=conversion;
      run(plan,64,32);
      int prev=read_at(0,0,0,0);
      assert(prev==16);
      for (unsigned x=1;x<64;x++) {
         int value=read_at(x,8,0,0);
         assert(value>=prev && value<=235 && read_at(x,3,0,1)==128);
         prev=value;
      }
      assert(prev>210);
   }
   // Black and white captions, a transparent border and partial alpha.
   memset(atlas,0,sizeof atlas);
   memset(atlas+4*64,255,8*64);
   plan.conversion=VIDEO_KEEP;
   plan.first=4; plan.end=12;
   for (unsigned c=SUB_709;c<SUB_COLORS;c++) {
      plan.caption=c;
      plan.out_10=c==SUB_PQ || c==SUB_HLG;
      run(plan,64,32);
      assert(read_at(0,0,plan.out_10,0)==(plan.out_10?64:16));
      int white=read_at(0,15,plan.out_10,0);
      if (c==SUB_PQ) assert(abs(white-573)<=1);
      else if (c==SUB_HLG) assert(abs(white-721)<=2);
      else assert(white==235);
      assert(read_at(0,7,plan.out_10,1)==(plan.out_10?512:128));
   }
   plan.caption=SUB_709;
   plan.out_10=0;
   memset(atlas+4*64,128,8*64);
   run(plan,64,32);
   assert(read_at(0,15,0,0)==126);
}

int main(void) {
   for (unsigned x=0;x<PITCH;x++) for (unsigned y=0;y<ROWS;y++)
      assert(vpp_address(x,y,PITCH)==gpup_tiled_byte(VER,PITCH,x,y));
   transform();
   color();
   printf("VPP reference: %s, %u frames, rotation, crop, HDR and overlays ok\n",
          VER==120?"Y":"Tile4",count);
}
