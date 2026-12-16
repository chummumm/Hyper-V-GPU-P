// Full-frame P010 downsampling. One workgroup shares the horizontal
// weights of 16 columns and the vertical weights of 8 rows. 4:2:0
// planes have the same scale, so a lane reuses its taps for UV.
Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
RWTexture2D<unorm float> outY : register(u0);
RWTexture2D<unorm float2> outUV : register(u1);
SamplerState lin : register(s0);
cbuffer Params : register(b0) { uint4 allocation; uint2 visible; uint2 target; };

// 64 pairs per axis cover Lanczos2 reductions through 32:1.
groupshared float2 taps[64][24];

float kernel(float x)
{
    float a=3.14159265359*abs(x);
    if (a<0.0001) return 1.0;
    if (a>=6.28318530718) return 0.0;
    return 2.0*sin(a)*sin(0.5*a)/(a*a);
}

// Do not combine taps across a zero of the filter. Within each lobe,
// linear sampling exactly folds two same-sign weights into one fetch.
float2 make_pair(uint pixel, uint k, float scale, uint side, uint middle)
{
    float center=(float(pixel)+0.5)*scale;
    bool left=k<side;
    bool right=k>=side+middle;
    float low=left?-2.0:(right?1.0:-1.0);
    float high=left?-1.0:(right?2.0:1.0);
    uint pair_index=k-(left?0:(right?side+middle:side));
    float first=ceil(center+low*scale-0.5)+0.5+2.0*pair_index;
    float endpos=center+high*scale;
    float a=first<endpos?kernel((first-center)/scale):0.0;
    float b=first+1.0<endpos?kernel((first+1.0-center)/scale):0.0;
    float w=a+b;
    return float2(first+(abs(w)>1e-8?saturate(b/w):0.0),w);
}

[numthreads(16,8,1)]
void main(uint3 tid: SV_DispatchThreadID, uint3 local: SV_GroupThreadID, uint lane: SV_GroupIndex)
{
    uint2 p=tid.xy;
    float2 ratio=float2(visible)/float2(target);
    uint2 side=(visible+2*target-1)/(2*target);
    uint2 middle=(visible+target-1)/target;
    uint2 count=2*side+middle;
    uint2 origin=p-local.xy;
    uint nx=16*count.x;
    for (uint j=lane;j<nx+8*count.y;j+=128) {
        if (j<nx)
            taps[j/16][j%16]=make_pair(origin.x+j%16,j/16,ratio.x,side.x,middle.x);
        else {
            uint i=j-nx;
            taps[i/8][16+i%8]=make_pair(origin.y+i%8,i/8,ratio.y,side.y,middle.y);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(p>=allocation.zw)) return;
    if (any(p>=target)) {
        outY[p]=4096.0/65535;
        if (all(p<allocation.zw/2)) outUV[p]=32768.0/65535;
        return;
    }
    bool uv=all(p<target/2);
    float3 value=0;
    float norm=0;
    [loop] for (uint y=0;y<count.y;++y) {
        float2 ty=taps[y][16+local.y];
        [loop] for (uint x=0;x<count.x;++x) {
            float2 tx=taps[x][local.x];
            float w=tx.y*ty.y;
            float2 at=float2(tx.x,ty.x);
            float2 pos=clamp(at,0.5,float2(visible)-0.5)/float2(allocation.xy);
            value.x+=w*luma.SampleLevel(lin,pos,0);
            if (uv) {
                pos=clamp(at,0.5,float2(visible/2)-0.5)/float2(allocation.xy/2);
                value.yz+=w*chroma.SampleLevel(lin,pos,0);
            }
            norm+=w;
        }
    }
    float3 packed=round(clamp(value*(65535.0/64.0)/max(norm,1e-6),0,1023))*(64.0/65535.0);
    outY[p]=packed.x;
    if (all(p<allocation.zw/2)) outUV[p]=uv?packed.yz:32768.0/65535;
}
