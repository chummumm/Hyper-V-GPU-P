// SPDX-License-Identifier: MIT
// Limited-range P010 (BT.2020 PQ) to NV12 (BT.709), both Intel Tile4.
// One work item covers a 2x2 block. The chroma sample is left co-sited.
inline uint tile(uint x, uint y, uint pitch) {
   uint col=x>>2;
   uint i = (y>>5)*pitch*8 + ((y&31)>>3)*256 + ((y&7)>>2)*64 +
            (y&3)*4 + (col>>5)*1024 + ((col&31)>>4)*128 +
            ((col&15)>>2)*16 + (col&3);
   return i*4 + (x&3);
}
inline float curve(float x) {
   return (x*(0.15f*x+0.05f)+0.004f)/(x*(0.15f*x+0.5f)+0.06f)-1.0f/15.0f;
}
inline float3 pq(float y, float u, float v, float norm) {
   float3 rgb = y+(float3)(1.47460f*v, -0.16455f*u-0.57135f*v, 1.88140f*u);
   float3 p = native_powr(fmax(rgb,0.0f),(float3)(1.0f/78.84375f));
   float3 n = fmax(p-0.8359375f,0.0f)/fmax(18.8515625f-18.6875f*p,0.000001f);
   float3 r = 100.0f*native_powr(n,(float3)(1.0f/0.1593017578125f));
   float3 c = (float3)(dot(r,(float3)(1.66049f,-0.58764f,-0.07285f)),
                       dot(r,(float3)(-0.12455f,1.13290f,-0.00835f)),
                       dot(r,(float3)(-0.01815f,-0.10058f,1.11873f)));
   float sig=fmax(1.e-6f,fmax(c.x,fmax(c.y,c.z)));
   float grey=dot(c,(float3)(0.2126f,0.7152f,0.0722f));
   float blend=native_powr(fmax(sig-0.18f,1.e-6f)/sig,20.0f);
   return mix(c,(float3)(grey),blend)*(fmin(curve(sig)*norm,1.0f)/sig);
}
inline float3 gamma709(float3 rgb) {
   return native_powr(fmax(rgb,0.0f),(float3)(1.0f/2.4f));
}
inline uchar luma(float3 rgb) {
   return convert_uchar_sat_rte(16.0f+219.0f*dot(gamma709(rgb),(float3)(0.2126f,0.7152f,0.0722f)));
}
__attribute__((intel_reqd_sub_group_size(32)))
__attribute__((reqd_work_group_size(1024, 1, 1)))
__kernel void gpup_hable(__global const uchar *src, __global uchar *dst,
                         uint layout, uint sp, uint dp, float norm) {
   uint id=get_global_id(0), i=id&2047, j=id>>11;
   if (i>=(layout&65535)) return;
   uint row=(layout>>16)&32767;
   float2 uv = convert_float2(vload2(0,(__global const ushort *)(src+sp*row+tile(i*4,j,sp))));
   uv=(uv*(1.f/257.f)-128.f)/224.f;
   float3 cc=(float3)(0);
   #pragma unroll 1
   for (uint k=0;k<2;k++) {
      uint y=j*2+k;
      float2 yv=convert_float2(vload2(0,(__global const ushort *)(src+tile(i*4,y,sp))));
      yv=(yv*(1.f/257.f)-16.f)/219.f;
      float3 left=pq(yv.s0,uv.s0,uv.s1,norm);
      if (!k) cc=left; else if (!(layout >> 31)) cc=(cc+left)*0.5f;
      float3 right=pq(yv.s1,uv.s0,uv.s1,norm);
      vstore2((uchar2)(luma(left),luma(right)),0,dst+tile(i*2,y,dp));
   }
   cc=gamma709(cc);
   float2 outuv=(float2)(dot(cc,(float3)(-0.11457f,-0.38543f,0.50000f)),
                         dot(cc,(float3)(0.50000f,-0.45415f,-0.04585f)));
   vstore2(convert_uchar2_sat_rte(outuv*224.f+128.f),0,dst+row*dp+tile(i*2,j,dp));
}
