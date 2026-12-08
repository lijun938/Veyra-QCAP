// SPDX-License-Identifier: GPL-3.0-only
#include "HdrColor.hlsli"

Texture2D<float4> hud : register(t0);
Texture2D<float4> pqBackground : register(t1);
cbuffer Constants : register(b0) { uint mode; } // SDR, scRGB, HDR10

float4 vsMain(uint id : SV_VertexID) : SV_Position {
    float2 uv=float2((id << 1) & 2, id & 2);
    return float4(uv*float2(2,-2)+float2(-1,1),0,1);
}

float4 psMain(float4 position : SV_Position) : SV_Target {
    const uint2 pixel=uint2(position.xy);
    const float4 over=hud.Load(int3(pixel,0));
    if (over.a==0.0) discard;
    if (mode==0) return over;

    // Qt exports premultiplied sRGB. Convert the straight UI color to
    // linear light before using the diffuse HDR white level (203 nits).
    const float3 encoded=saturate(over.rgb/over.a);
    const float3 light=select(encoded<=0.04045,encoded/12.92,
                             pow((encoded+0.055)/1.055,2.4))*(203.0/80.0);
    if (mode==1) return float4(light*over.a,over.a);
    if (mode==3) return float4(HdrEncodePq(light)*over.a,over.a);
    const float3 background=HdrDecodePq(pqBackground.Load(int3(pixel,0)).rgb);
    return float4(HdrEncodePq(lerp(background,light,over.a)),1.0);
}
