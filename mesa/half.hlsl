// Exact 2:1 P010 reduction. Two bilinear tap pairs per side approximate
// an eight-tap Lanczos2 filter. Quantize into the high ten bits of R16.
Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
RWTexture2D<unorm float> outY : register(u0);
RWTexture2D<unorm float2> outUV : register(u1);
SamplerState lin : register(s0);
cbuffer Params : register(b0) { uint4 allocation; uint2 visible; };
static const float offsets[4]={-2.6744634809,-0.7115094088,0.7115094088,2.6744634809};
static const float weights[4]={-0.0508033660,0.5508033660,0.5508033660,-0.0508033660};

#define FILTER(tex, dst, size, alloc) \
  [unroll] for(int j=0;j<4;j++) { \
    [unroll] for(int i=0;i<4;i++) { \
      float2 sampleAt = clamp(center+float2(offsets[i],offsets[j]),0.5,float2(size)-0.5); \
      dst += (weights[i]*weights[j])*tex.SampleLevel(lin,sampleAt/float2(alloc),0); \
    } \
  }
[numthreads(16,8,1)]
void main(uint3 tid: SV_DispatchThreadID) {
    uint2 p=tid.xy;
    if(any(p>=allocation.zw))return;
    if(any(p>=visible/2)) { outY[p]=4096.0/65535; }
    else {
        float2 center=2.0*p+1.0;
        float a=0;
        FILTER(luma,a,visible,allocation.xy)
        outY[p]=round(clamp(a*(65535.0/64.0),0,1023))*(64.0/65535.0);
    }
    if(any(p>=allocation.zw/2)) return;
    if(any(p>=visible/4)) {outUV[p]=32768.0/65535;return;}
    float2 center=2.0*p+1.0;
    float2 c=0;
    FILTER(chroma,c,visible/2,allocation.xy/2)
    outUV[p]=round(clamp(c*(65535.0/64.0),0,1023))*(64.0/65535.0);
}
