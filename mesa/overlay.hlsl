// Limited-range BT.709, BGRA over NV12. One thread owns
// a 2x2 luma block and the single shared chroma sample for that block.
Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
Texture2D<float4> overlay : register(t2);
RWTexture2D<unorm float> outY : register(u0);
RWTexture2D<unorm float2> outUV : register(u1);
cbuffer Params : register(b0) { uint4 allocation; uint2 visible; };

[numthreads(16,8,1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint2 uv=tid.xy;
    if (any(uv >= allocation.zw/2))
        return;
    float4 average=0;
    [unroll] for(uint i=0;i<4;i++) {
        uint2 p=2*uv+uint2(i&1,i>>1);
        float4 fg=all(p<visible)?overlay.Load(int3(p,0)):0;
        // Preserve the video processor's per-pixel alpha response.
        fg.rgb*=fg.a;
        float y=dot(fg.rgb,float3(0.2126,0.7152,0.0722));
        float background=luma.Load(int3(p,0));
        outY[p]=background*(1-fg.a)+(219*y+16*fg.a)/255;
        average+=0.25*float4(fg.b,fg.r,y,fg.a);
    }
    float2 offset=(average.xy-average.z)*float2(0.5389092477,0.6350012700);
    outUV[uv]=chroma.Load(int3(uv,0))*(1-average.w)+(224*offset+128*average.w)/255;
}
