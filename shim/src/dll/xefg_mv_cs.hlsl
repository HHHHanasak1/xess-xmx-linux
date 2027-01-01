// xefg_mv_cs.hlsl - IGDEXT_XEFG_FIX_MV (XefgInputs.cpp): a game's motion vectors for XeSS-FG, with 0 in place of every
// vector that is as long as the screen or longer, infinite or NaN. The root signature is in the compiled shader too.
// xefg_mv_cs.inc holds the bytes that fxc /nologo /T cs_5_0 /E main /O3 /Gis /Qstrip_reflect /Qstrip_debug makes of it.
cbuffer C : register(b0)
{
    float2 lim;     // the screen's width and height in the texture's units
    uint2 at;       // the vectors' place in the texture
};
Texture2D<float2> game : register(t0);
RWTexture2D<float2> xefg : register(u0);

[RootSignature("RootConstants(num32BitConstants = 4, b0), DescriptorTable(SRV(t0), UAV(u0))")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const float2 v = game[id.xy + at];
    xefg[id.xy + at] = all(abs(v) < lim) ? v : 0;   // a NaN is not less than anything
}
