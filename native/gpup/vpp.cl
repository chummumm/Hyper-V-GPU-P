// SPDX-License-Identifier: MIT
// One work item for a luma sample or an interleaved chroma pair. Use
// stateless addresses to preserve PRIME identity, including client pools.
// Same limited-range code values, primaries and shoulder as prepare-pq.py.
#include "vpp_params.h"

static inline uint vpp_address(uint x, uint y, uint pitch) {
   uint tile = (y/32)*32*pitch + x/128*4096;
#ifdef GPUP_Y
   return tile + (x/16%8)*512 + y%32*16 + x%16;
#else
   return tile + (y/8%4)*1024 + (y/4%2)*256 + y%4*16 +
          x/64%2*512 + x/16%4*64 + x%16;
#endif
}

static inline float vpp_read(__global const uchar *src, uint x, uint y,
                             uint pitch, uint ten) {
   uint a = vpp_address(x<<ten, y, pitch);
   if (!ten) return src[a];
   return (((uint)src[a+1]<<2) | (src[a]>>6)) * .25f;
}

static inline void vpp_write(__global uchar *dst, uint x, uint y,
                             uint pitch, uint ten, float v) {
   uint a = vpp_address(x<<ten, y, pitch);
   if (ten) {
      uint n = (uint)clamp(v*4.f+.5f,0.f,1023.f);
      dst[a] = (uchar)(n<<6);
      dst[a+1] = (uchar)(n>>2);
   } else {
      dst[a] = (uchar)clamp(v+.5f,0.f,255.f);
   }
}

// Pixel-centre sampling with clamping at the *crop* edges. Undo mirror
// then rotation. Coordinates are in the output plane's own pixel grid.
static inline float vpp_axis(__global const struct gpup_vpp *p, uint axis,
                             float u, float v, uint chroma) {
   uint input = axis ^ (p->rotation & 1);
   uint flipped = (p->rotation == 2 || p->rotation == (axis?1:3)) ^
                  (p->mirror == (input?2:1));
   float f = input ? v : u;
   float size = (float)((axis?p->height:p->width)>>chroma);
   float origin = (float)((axis?p->y:p->x)>>chroma);
   return origin + clamp((flipped?1.f-f:f)*size-.5f,0.f,size-1.f);
}

static inline float vpp_sample(__global const uchar *src, __global const struct gpup_vpp *p,
                               float u, float v, uint channel) {
   uint uv = channel!=0;
   if (uv) src += p->in_uv;
   float fx = vpp_axis(p,0,u,v,uv), fy = vpp_axis(p,1,u,v,uv);
   uint x=(uint)(fx+(p->linear?0.f:.5f)), y=(uint)(fy+(p->linear?0.f:.5f));
   fx -= x; fy -= y;
   x=(x<<uv)+(channel==2);
   float a=vpp_read(src,x,y,p->in_pitch,p->in_10);
   if (!p->linear) return a;
   uint x1=x+((uint)(fx>0.f)<<uv), y1=y+(fy>0.f);
   float b=vpp_read(src,x1,y,p->in_pitch,p->in_10);
   float c=vpp_read(src,x,y1,p->in_pitch,p->in_10);
   float d=vpp_read(src,x1,y1,p->in_pitch,p->in_10);
   return mix(mix(a,b,fx),mix(c,d,fx),fy);
}

static inline float norm(float x) { return clamp(x,0.f,1.f); }
static inline float power_pos(float x, float exponent) {
   return native_exp2(native_log2(fmax(x,1e-30f))*exponent);
}
static inline float to_light(float x, uint hlg) {
   x=norm(x);
   if (hlg) return x<=.5f ? x*x/3.f :
      (native_exp2((x-.55991073f)*8.0676f)+.28466892f)/12.f;
   x=power_pos(x,32.f/2523.f);
   return power_pos(norm((x-3424.f/4096.f)/(2413.f/128.f-x*(2392.f/128.f))),16384.f/2610.f);
}
static inline float from_light(float x, uint hlg) {
   if (hlg) return x<=1.f/12.f ? sqrt(3.f*x) :
      .17883277f*.69314718f*native_log2(12.f*x-.28466892f)+.55991073f;
   x=power_pos(x*.0203f,2610.f/16384.f);
   return power_pos((3424.f/4096.f+2413.f/128.f*x)/(1.f+2392.f/128.f*x),2523.f/32.f);
}
typedef struct { float y,u,v; } vpp_pixel;
static inline vpp_pixel from_rgb(float r,float g,float b,float kr,float kb,float a) {
   float y=kr*r+(1.f-kr-kb)*g+kb*b;
   return (vpp_pixel){16.f*a+219.f*y,128.f*a+112.f*(b-y)/(1.f-kb),
                      128.f*a+112.f*(r-y)/(1.f-kr)};
}
static inline vpp_pixel vpp_color(vpp_pixel yuv, uint mode) {
   float y=(yuv.y-16.f)/219.f, u=(yuv.u-128.f)/224.f, v=(yuv.v-128.f)/224.f;
   if (mode==VIDEO_601_709 || mode==VIDEO_709_601) {
      uint sd = mode==VIDEO_601_709;
      float kr=sd?.299f:.2126f, kb=sd?.114f:.0722f;
      float r=y+2.f*(1.f-kr)*v, b=y+2.f*(1.f-kb)*u;
      float g=(y-kr*r-kb*b)/(1.f-kr-kb);
      return from_rgb(r,g,b,sd?.2126f:.299f,sd?.0722f:.114f,1.f);
   }
   uint hlg=mode==VIDEO_HLG709;
   float r=to_light(y+1.4746f*v,hlg), b=to_light(y+1.8814f*u,hlg);
   float g=to_light(y-.1645531268f*u-.5713531268f*v,hlg);
   float gain=hlg?.1f*power_pos(.2627f*r+.678f*g+.0593f*b,.2f):1.f;
   float red=norm(gain*(1.660491f*r-.587641f*g-.072850f*b));
   float green=norm(gain*(-.124550f*r+1.132900f*g-.008350f*b));
   float blue=norm(gain*(-.018151f*r-.100579f*g+1.118730f*b));
   float scale=1.f/(fmax(fmax(red,green),blue)+.01f);
   return from_rgb(power_pos(red*scale,1.f/2.4f),power_pos(green*scale,1.f/2.4f),
                   power_pos(blue*scale,1.f/2.4f),.2126f,.0722f,1.f);
}

static inline float vpp_layer(__global const uchar *atlas, uint pitch,
                              uint x, uint y, uint channel) {
   return (float)atlas[y*pitch+x*4+channel]/255.f;
}
static inline vpp_pixel vpp_over(vpp_pixel base, __global const struct gpup_vpp *p,
                                 float u, float v) {
   float x=clamp(u*p->caption_width-.5f,0.f,(float)(p->caption_width-1));
   float y=clamp(v*p->caption_height-.5f,0.f,(float)(p->caption_height-1));
   uint i=(uint)x,j=(uint)y,i1=i+(x>i),j1=j+(y>j);
   if (j1<p->first || j>=p->end) return base;
   __global const uchar *atlas=(__global const uchar *)(((ulong)p->atlas_hi<<32) | p->atlas_lo);
   uint stride=p->caption_pitch;
   float rgba[4];
#pragma unroll
   for (unsigned c=0;c<4;c++) {
      float top=mix(vpp_layer(atlas,stride,i,j,c),vpp_layer(atlas,stride,i1,j,c),x-i);
      float bottom=mix(vpp_layer(atlas,stride,i,j1,c),vpp_layer(atlas,stride,i1,j1,c),x-i);
      rgba[c]=mix(top,bottom,y-j);
   }
   float r=rgba[2],g=rgba[1],b=rgba[0],a=rgba[3];
   if (a<=0.f) return base;
   uint hlg=p->caption==SUB_HLG, hdr=hlg || p->caption==SUB_PQ;
   if (hdr) {
      r=power_pos(norm(r/a),2.2f); g=power_pos(norm(g/a),2.2f); b=power_pos(norm(b/a),2.2f);
      float red=.627404f*r+.329283f*g+.043313f*b;
      float green=.069097f*r+.919540f*g+.011363f*b;
      float blue=.016391f*r+.088013f*g+.895596f*b;
      float gain=hlg ? power_pos(.2627f*red+.678f*green+.0593f*blue+1e-10f,1.f/1.2f-1.f)*
                         power_pos(.203f,1.f/1.2f) : 1.f;
      r=a*from_light(norm(red*gain),hlg);
      g=a*from_light(norm(green*gain),hlg);
      b=a*from_light(norm(blue*gain),hlg);
   }
   uint sd=p->caption==SUB_601;
   vpp_pixel layer=from_rgb(r,g,b,hdr?.2627f:sd?.299f:.2126f,hdr?.0593f:sd?.114f:.0722f,a);
   return (vpp_pixel){base.y*(1.f-a)+layer.y,base.u*(1.f-a)+layer.u,base.v*(1.f-a)+layer.v};
}

#ifndef GPUP_HOST_REFERENCE
__attribute__((intel_reqd_sub_group_size(16)))
__attribute__((reqd_work_group_size(256,1,1)))
__kernel
#endif
void gpup_vpp_stage(__global const uchar *src, __global uchar *dst,
                    uint width, uint height, uint lo, uint hi) {
   uint i=get_global_id(0), pixels=width*height;
   if (i>=pixels+pixels/4) return;
   __global const struct gpup_vpp *p=(__global const struct gpup_vpp *)(((ulong)hi<<32)|lo);
   uint uv=i>=pixels;
   if (uv) i-=pixels;
   uint w=width>>uv, h=height>>uv, x=i%w, y=i/w;
   float u=((float)x+.5f)/(p->extend?(p->width>>uv):w);
   float v=((float)y+.5f)/(p->extend?(p->height>>uv):h);
   vpp_pixel a={0,0,0};
   if (!uv || p->conversion) a.y=vpp_sample(src,p,u,v,0);
   if (uv || p->conversion) {
      a.u=vpp_sample(src,p,u,v,1);
      a.v=vpp_sample(src,p,u,v,2);
   }
   if (p->conversion) a=vpp_color(a,p->conversion);
   if (p->caption) a=vpp_over(a,p,u,v);
   if (uv) {
      vpp_write(dst+p->out_uv,x*2,y,p->out_pitch,p->out_10,a.u);
      vpp_write(dst+p->out_uv,x*2+1,y,p->out_pitch,p->out_10,a.v);
   } else vpp_write(dst,x,y,p->out_pitch,p->out_10,a.y);
}
