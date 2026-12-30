#pragma once
#include <cstdint>

// THE MOTION VECTORS' SHADER and its constants, for render/dlss.cpp (which says
// what it does and why) and for the offline test of it.
namespace mvshader {

const char kMvHlsl[] = R"(
cbuffer Frame : register(b0) {
    row_major float4x4 InvVPj;          // this render: clip -> world, as rasterised
    row_major float4x4 InvVPprevGame;   // the game's previous camera (+ this jitter)
    row_major float4x4 VPz;             // this eye's last render, without its jitter
    row_major float4x4 VPy;             // the previous render, as rasterised
    row_major float4x4 InvVPy;
    float4 CamY;                        // the previous render's camera position
    float2 Size; float2 InvSize;
    float2 JitterPx; uint Mode; uint HaveY;
    row_major float4x4 VPprevGame;      // InvVPprevGame's inverse
    float4 OHi; float4 OLo;             // where the world is moved to, for Virt's
    uint Build; uint3 Pad;
};
// The previous camera the velocities were drawn with instead of the game's, if
// Build says so (render/velocity_pass.hpp).
cbuffer Virt : register(b1) {
    row_major float4x4 VirtVP;
    row_major float4x4 VirtRel;
    row_major float4x4 VirtInv;
    float4 VirtOHi; float4 VirtOLo;
    uint VirtBuild; uint3 VirtPad;
};
Texture2D<float4>   Velocity  : register(t0);   // the game's, this render
Texture2D<float>    Depth     : register(t1);   // the game's R16 device depth
Texture2D<float4>   MotionY   : register(t2);   // the previous render's motion field
Texture2D<float>    DepthY    : register(t3);   // the previous render's depth
RWTexture2D<float2> OutMV     : register(u0);
RWTexture2D<float>  OutDepth  : register(u1);   // DLSS's depth; the next render's DepthY
RWTexture2D<float4> OutMotion : register(u2);   // the next render's MotionY
// Every 16th moving pixel: how many, how many whose vector fits Virt better than
// the game's previous camera, how many cut off at 256 px, how many found in the
// render before.
RWByteAddressBuffer Votes     : register(u3);

float3 unproject(float4x4 inv, float2 px, float d)
{
    const float2 ndc = float2(px.x * InvSize.x * 2.0 - 1.0, 1.0 - px.y * InvSize.y * 2.0);
    const float4 w = mul(inv, float4(ndc, d, 1.0));
    return w.xyz / w.w;
}

float3 to_px(float4x4 m, float3 p)   // pixel x, y and device depth
{
    const float4 c = mul(m, float4(p, 1.0));
    const float2 ndc = c.xy / c.w;
    return float3((ndc.x * 0.5 + 0.5) * Size.x, (0.5 - ndc.y * 0.5) * Size.y, c.z / c.w);
}

[numthreads(8, 8, 1)]
void CS_MotionVectors(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)Size.x || id.y >= (uint)Size.y) return;
    const float2 p = float2(id.xy) + 0.5;
    const float  d = Depth[id.xy];
    OutDepth[id.xy] = d;
    const float3 W = unproject(InvVPj, p, d);
    const float4 v = Velocity[id.xy];
    float3 Wz = W;
    float4 motion = float4(0.0, 0.0, 0.0, 0.0);
    if (!(v.x == 1.0 && v.y == 1.0)) {
        const float2 s   = v.xy * 2.007874 - 1.0;
        const float2 dpx = sign(s) * s * s * 256.0;          // current - previous, px
        const bool  own  = VirtBuild == Build && Build != 0;
        const bool  cut  = max(abs(s.x), abs(s.y)) >= 0.999;
        const float3 off = (VirtOHi.xyz - OHi.xyz) + (VirtOLo.xyz - OLo.xyz);
        bool chained = false;
        // Cut off at 256 px: it says nothing, and the surface standing still is a
        // far better guess than where the stump of the vector ends.
        float3 Wy = W;
        if (!cut) Wy = own ? unproject(VirtInv, p - dpx, v.z) + off
                           : unproject(InvVPprevGame, p - dpx, v.z);
        motion = float4(W - Wy, 1.0);
        // This eye's last render is two back. What happened between those two is
        // looked up below; not found, the surface kept its speed.
        Wz = Mode == 1 ? Wy - motion.xyz : Wy;
        if (Mode == 1 && HaveY != 0) {
            const float3 q = to_px(VPy, Wy);
            if (q.x >= 0.0 && q.y >= 0.0 && q.x < Size.x && q.y < Size.y) {
                const int2   qi  = int2(q.xy);
                const float4 m   = MotionY[qi];
                const float3 Wq  = unproject(InvVPy, float2(qi) + 0.5, DepthY[qi]);
                const float  tol = 0.05 * length(Wy - CamY.xyz) + 0.05;
                if (m.w > 0.5 && distance(Wq, Wy) < tol) { Wz = Wy - m.xyz; chained = true; }
            }
        }
        if (own && (id.x & 3) == 0 && (id.y & 3) == 0) {
            const float2 a = to_px(VirtRel, W - off).xy - p;
            const float2 b = clamp(to_px(VPprevGame, W).xy - p, -256.0, 256.0);
            uint was;
            Votes.InterlockedAdd(0, 1, was);
            if (distance(-dpx, a) < distance(-dpx, b)) Votes.InterlockedAdd(4, 1, was);
            if (cut)     Votes.InterlockedAdd(8, 1, was);
            if (chained) Votes.InterlockedAdd(12, 1, was);
        }
    }
    OutMotion[id.xy] = motion;
    if (Mode == 2) { OutMV[id.xy] = float2(0.0, 0.0); return; }
    OutMV[id.xy] = to_px(VPz, Wz).xy - (p - JitterPx);
}
)";

struct CbFrame {
    float    invVPj[16];
    float    invVPprevGame[16];
    float    vpZ[16];
    float    vpY[16];
    float    invVPy[16];
    float    camY[4];
    float    size[2], invSize[2];
    float    jitterPx[2];
    uint32_t mode, haveY;
    float    vpPrevGame[16];
    float    oHi[4], oLo[4];
    uint32_t build, pad[3];
};
static_assert(sizeof(CbFrame) % 16 == 0, "constant buffer size");

} // namespace mvshader
