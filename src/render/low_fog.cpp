#include "render/low_fog.hpp"
#include "hooks/shader_cull.h"
#include "common/log.h"

#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace lowfog {
namespace {

// The ground of the fog, twice as fine and without its steps.
const char kSmooth[] = R"(
Texture2D<float4> from : register(t0);
RWTexture2D<float> to : register(u0);
SamplerState lin : register(s0);
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    float2 a, b;
    from.GetDimensions(a.x, a.y);
    to.GetDimensions(b.x, b.y);
    float2 uv = (id.xy + .5) / b;
    float sum = 0, all = 0;
    for (int y = -5; y <= 5; ++y)
        for (int x = -5; x <= 5; ++x) {
            float w = exp(-(x * x + y * y) / (2 * 1.8 * 1.8));
            sum += w * from.SampleLevel(lin, uv + float2(x, y) / a, 0).x;
            all += w;
        }
    to[id.xy] = sum / all;
}
)";

const char kFog[] = R"(
cbuffer Target : register(b0) { float2 pixel; };        // 1 / the size of the picture
cbuffer Camera : register(b1) { float4 cam[16]; };      // eye, view direction, rows x y z w
cbuffer Scene  : register(b2) { float4 S[64]; };
cbuffer Fog    : register(b4)
{
    float3 cShadow; float density; float3 cLight; float drift;
    float4 mapOrigin; float4 corner[4]; float3 sun; float start; float patternScale;
};
cbuffer Object : register(b5) { float4 obj[4]; };
Texture2D<float4> ground : register(t0), pattern : register(t2), light1 : register(t55), light2 : register(t56), terrain : register(t61), depth : register(t80);
SamplerState edge : register(s0), tile : register(s1);

static const int kParts = 8, kSteps = 4;

// Along the ray through a pixel, 1 long along the view: times the depth is the way to the scene.
float3 look(float2 uv)
{
    float2 at = float2(uv.x * 2 - 1, 1 - uv.y * 2);
    float3 w = cam[5].xyz;
    if (dot(w, w) > .5) {
        float2 lean = float2(dot(cam[2].xyz, w), dot(cam[3].xyz, w));
        float3 x = cam[2].xyz - lean.x * w, y = cam[3].xyz - lean.y * w;
        return w + x * (at.x - lean.x) / max(dot(x, x), 1e-6) + y * (at.y - lean.y) / max(dot(y, y), 1e-6);
    }
    float3 d = lerp(lerp(corner[1].xyz, corner[0].xyz, uv.y), lerp(corner[2].xyz, corner[3].xyz, uv.y), uv.x);
    return d / dot(d, cam[1].xyz);
}

struct Light { float open; float3 c; float high; };     // how open to the sky, colour, height of the light's edge

Light lightAt(float3 p)
{
    float2 uv = min(max((p.xz - S[0].zw) * S[1].xy, S[63].xy), S[1].zw) + S[59].zw;
    float4 a = light1.SampleLevel(edge, uv, 0), b = light2.SampleLevel(edge, uv, 0);
    Light l;
    l.open = a.w * a.w;
#if DEEP
    l.high = 0;
    l.c = 0;
    if (S[0].y > 0) {
        float h = terrain.SampleLevel(edge, (p.xz - S[54].xy + .5) * S[54].zw, 0).x * S[55].x + b.z * 16 - p.y;
        float2 n = b.xy * 2 - 1;
        float up = sqrt(max(1 - dot(n, n), 0)) * h * (2. / 3);
        up = saturate(up / max(length(float3(n.x, up, n.y)), 1e-5));
        l.c = pow(max(a.xyz, 0), 2.2) * S[0].y * 6 * saturate(2 - 2 * abs(h / max(b.w * 32, 1e-5))) * lerp(obj[2].z, 1, up);
    }
#else
    l.c = 0;
    l.high = (b.z + b.w * .003922) * S[4].x;
#endif
    return l;
}

float3 headlights(float3 p)
{
    float3 sum = 0;
#if DEEP
    for (int i = 0; i < 4; ++i) {
        float3 d = p - S[24 + i].xyz;
        float far = dot(d, d);
        if (far >= S[8 + i].z * S[8 + i].z) continue;
        far = sqrt(far);
        d /= max(far, 1e-4);
        float k = dot(d, S[20 + i].xyz) - S[12 + i].x;
        if (k <= 0) continue;
        k = saturate(k * S[12 + i].y);
        float down = saturate(-d.y);
        sum += k * k * .95 * saturate((far - 3) / 3) * (1 - saturate((far - S[8 + i].x) * S[8 + i].y)) * lerp(.1, 1, down) * S[16 + i].xyz;
    }
#endif
    return sum;
}

float4 main(float2 unused : TEXCOORD0, float4 pos : SV_Position) : SV_Target
{
    float3 eye = cam[0].xyz, d = look(pos.xy * pixel);
    float2 dots;
    depth.GetDimensions(dots.x, dots.y);
    float size = length(d), z = depth.Load(int3(pos.xy * pixel * dots, 0)).x;
    d /= size;
#if DEEP
    const float unit = .5 + .1 * S[0].y;                // the game's step: what the density is counted in
#else
    const float unit = .5;
#endif
    const float all = min(z > .001 ? z * size - start : 1e6, 128 * unit);
    if (all <= 0) return 0;

    float2 texels;
    pattern.GetDimensions(texels.x, texels.y);
    const float scale = patternScale * .25, flat_ = length(d.xz);
    const float2 wind = S[0].x * drift * float2(.01, .02);
#if DEEP
    const bool lamps = any(float4(S[8].z, S[9].z, S[10].z, S[11].z) != 0);
#else
    float sunlit = 1;
#endif
    float3 colour = 0;
    float mask = 0, from = 0;
    Light a = lightAt(eye + d * start), b;
    for (int i = 0; i < kParts; ++i) {
        const float t0 = float(i) / kParts, t1 = float(i + 1) / kParts;
        const float e0 = all * t0 * (.4 + .6 * t0), e1 = all * t1 * (.4 + .6 * t1);
        b = lightAt(eye + d * (start + e1));
        for (int k = 0; k < kSteps; ++k) {
            const float u = t0 + (k + 1.) / (kParts * kSteps), to = all * u * (.4 + .6 * u), len = to - from, mid = (to + from) * .5;
            from = to;
            const float3 p = eye + d * (start + mid);
            const float m = saturate((mid - e0) / max(e1 - e0, 1e-5));
            const float above = p.y - ground.SampleLevel(edge, (p.xz - mapOrigin.xy) * mapOrigin.zw, 0).x * S[55].x;
            float dens = saturate(1.4 - .2 * above) * .0046;
#if DEEP
            if (dens <= 0) continue;
#endif
            const float lod = log2(max(len * flat_ * scale * texels.x * .7, 1));
            float n = pattern.SampleLevel(tile, p.xz * scale + above * float2(.02, -.015) + wind, lod).x;
#if DEEP
            const float open = lerp(a.open, b.open, m);
            dens *= n * open * len / unit;
            float3 c = lerp(a.c, b.c, m);
            if (lamps) c += headlights(p);
            colour += (cLight * c + cShadow) * dens;
            mask += dens;
#else
            n = lerp(n, saturate(4 * n - 2), S[0].y);
            dens *= n * lerp(a.open, b.open, m) * len / unit;
            const float want = saturate((p.y - lerp(a.high, b.high, m) + 1.5) * .5);
            sunlit = lerp(want, sunlit, pow(want > sunlit ? .94 : .2, len / unit));
            const float s = saturate(2.5 * sunlit);
            colour += (cShadow + (cLight - cShadow) * s * S[0].y) * dens;
            mask += dens + dens * s * S[0].y * .08;
#endif
        }
        a = b;
    }
    return float4(colour, mask) * density;
}
)";

constexpr UINT kSrv[] = {0, 2, 55, 56, 61}, kCb[] = {1, 2, 4, 5};
constexpr UINT kCbBytes = 4096;

std::atomic<void*> g_known[3][4] = {};                  // by Pass - 1
thread_local Pass  t_pass = Pass::None;
std::mutex         g_lock;

struct State {
    ComPtr<ID3D11PixelShader>         fog[2];           // without and with headlights
    ComPtr<ID3D11ComputeShader>       smooth;
    ComPtr<ID3D11SamplerState>        edge, tile;
    ComPtr<ID3D11Buffer>              cb[4];
    bool tried = false, ready = false;

    ComPtr<ID3D11Resource>            map;              // the fog's ground this was made from
    ComPtr<ID3D11ShaderResourceView>  ground;

    ID3D11DeviceContext*              ctx = nullptr;    // the walk that was listened to last
    ComPtr<ID3D11ShaderResourceView>  srv[5];
    bool deep = false, heard = false;
    bool works = false;                                 // the last overlay was ours: the walk need not be drawn
} g;

template <class T>
bool compile(const char* src, size_t n, const char* target, const D3D_SHADER_MACRO* m, T&& make)
{
    ComPtr<ID3DBlob> code, err;
    if (FAILED(D3DCompile(src, n, "low_fog", m, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        VRLOG("low fog: a shader does not compile: %.300s", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    return SUCCEEDED(make(code->GetBufferPointer(), code->GetBufferSize()));
}

void build(ID3D11Device* dev)
{
    if (g.tried) return;
    g.tried = true;
    const bool was = hooks::set_self_render(true);
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        const D3D_SHADER_MACRO m[] = {{"DEEP", i ? "1" : "0"}, {nullptr, nullptr}};
        ok = ok && compile(kFog, sizeof kFog - 1, "ps_5_0", m, [&](const void* p, size_t n) { return dev->CreatePixelShader(p, n, nullptr, &g.fog[i]); });
    }
    ok = ok && compile(kSmooth, sizeof kSmooth - 1, "cs_5_0", nullptr, [&](const void* p, size_t n) { return dev->CreateComputeShader(p, n, nullptr, &g.smooth); });
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    s.ComparisonFunc = D3D11_COMPARISON_NEVER;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ok = ok && SUCCEEDED(dev->CreateSamplerState(&s, &g.edge));
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ok = ok && SUCCEEDED(dev->CreateSamplerState(&s, &g.tile));
    const D3D11_BUFFER_DESC d{kCbBytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    for (auto& b : g.cb) ok = ok && SUCCEEDED(dev->CreateBuffer(&d, nullptr, &b));
    hooks::set_self_render(was);
    g.ready = ok;
    VRLOG("low fog: %s", ok ? "ready, drawn in the full picture" : "FAILED -- the game's own is drawn");
}

// What is in a slot now, copied: the game may write the buffer again before it is used.
bool keep_constants(ID3D11DeviceContext* ctx, UINT slot, ID3D11Buffer* to)
{
    ComPtr<ID3D11Buffer> b;
    UINT first = 0, count = 4096;
    ComPtr<ID3D11DeviceContext1> c1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&c1)))) c1->PSGetConstantBuffers1(slot, 1, &b, &first, &count);
    else ctx->PSGetConstantBuffers(slot, 1, &b);
    if (!b) return false;
    D3D11_BUFFER_DESC d;
    b->GetDesc(&d);
    if (first * 16 >= d.ByteWidth) return false;
    const UINT n = (std::min)({d.ByteWidth - first * 16, count * 16, kCbBytes});
    const D3D11_BOX box{first * 16, 0, 0, first * 16 + n, 1, 1};
    ctx->CopySubresourceRegion(to, 0, 0, 0, 0, b.Get(), 0, &box);
    return true;
}

bool smooth_ground(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* from)
{
    ComPtr<ID3D11Resource> r;
    from->GetResource(&r);
    if (r == g.map && g.ground) return true;
    ComPtr<ID3D11Texture2D> t, made;
    if (FAILED(r.As(&t))) return false;
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    ComPtr<ID3D11Device> dev;
    ctx->GetDevice(&dev);
    D3D11_TEXTURE2D_DESC o{};
    o.Width = (std::min)(d.Width * 2, 4096u);
    o.Height = (std::min)(d.Height * 2, 4096u);
    o.MipLevels = o.ArraySize = 1;
    o.Format = DXGI_FORMAT_R32_FLOAT;
    o.SampleDesc.Count = 1;
    o.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11UnorderedAccessView> u;
    ComPtr<ID3D11ShaderResourceView> v;
    if (FAILED(dev->CreateTexture2D(&o, nullptr, &made)) || FAILED(dev->CreateUnorderedAccessView(made.Get(), nullptr, &u)) ||
        FAILED(dev->CreateShaderResourceView(made.Get(), nullptr, &v))) return false;

    ComPtr<ID3D11ComputeShader> cs;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    ComPtr<ID3D11SamplerState> smp;
    ctx->CSGetShader(&cs, nullptr, nullptr);
    ctx->CSGetShaderResources(0, 1, &srv);
    ctx->CSGetUnorderedAccessViews(0, 1, &uav);
    ctx->CSGetSamplers(0, 1, &smp);
    const UINT keep = ~0u;
    ctx->CSSetShader(g.smooth.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 1, &from);
    ctx->CSSetUnorderedAccessViews(0, 1, u.GetAddressOf(), &keep);
    ctx->CSSetSamplers(0, 1, g.edge.GetAddressOf());
    ctx->Dispatch((o.Width + 7) / 8, (o.Height + 7) / 8, 1);
    ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), &keep);
    ctx->CSSetShader(cs.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 1, srv.GetAddressOf());
    ctx->CSSetSamplers(0, 1, smp.GetAddressOf());
    g.map = r;
    g.ground = v;
    VRLOG("low fog: a map of its ground, %ux%u, format %d, smoothed", d.Width, d.Height, (int)d.Format);
    return true;
}

// Said once for each thing that is missing.
bool without(int what, const char* name)
{
    static uint32_t s_said = 0;
    if (!(s_said >> what & 1)) VRLOG("low fog: the game's own is drawn, there is no %s", name);
    s_said |= 1u << what;
    return false;
}

bool listen(ID3D11DeviceContext* ctx, bool deep)
{
    g.heard = false;
    if (!g.ready) return false;
    static const char* const kSrvName[] = {"ground", "pattern", "light 1", "light 2", "terrain"}, * const kCbName[] = {"camera", "scene", "fog", "object"};
    for (int i = 0; i < 5; ++i) {
        g.srv[i].Reset();
        ctx->PSGetShaderResources(kSrv[i], 1, &g.srv[i]);
        if (!g.srv[i] && (deep || kSrv[i] != 61)) return without(i, kSrvName[i]);
    }
    for (int i = 0; i < 4; ++i)
        if (!keep_constants(ctx, kCb[i], g.cb[i].Get()) && (deep || kCb[i] != 5)) return without(8 + i, kCbName[i]);
    if (!smooth_ground(ctx, g.srv[0].Get())) return without(16, "smooth ground");
    g.srv[0] = g.ground;
    g.ctx = ctx;
    g.deep = deep;
    return g.heard = true;
}

bool overlay(ID3D11DeviceContext* ctx, void (*draw)(void*), void* arg)
{
    if (!g.ready) return false;
    if (!g.heard) return without(17, "first pass before it");
    if (g.ctx != ctx) return without(18, "first pass on the same context");
    g.heard = false;
    ComPtr<ID3D11ShaderResourceView> z;
    ctx->PSGetShaderResources(80, 1, &z);
    if (!z) return without(19, "depth");

    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11ShaderResourceView> srv[5];
    ComPtr<ID3D11SamplerState> smp[2];
    ComPtr<ID3D11Buffer> cb[4];
    UINT first[4] = {}, count[4] = {4096, 4096, 4096, 4096};
    ComPtr<ID3D11DeviceContext1> c1;
    ctx->QueryInterface(IID_PPV_ARGS(&c1));
    ctx->PSGetShader(&ps, nullptr, nullptr);
    ctx->PSGetSamplers(0, 2, smp[0].GetAddressOf());
    for (int i = 0; i < 5; ++i) ctx->PSGetShaderResources(kSrv[i], 1, &srv[i]);
    for (int i = 0; i < 4; ++i)
        if (c1) c1->PSGetConstantBuffers1(kCb[i], 1, &cb[i], &first[i], &count[i]);
        else ctx->PSGetConstantBuffers(kCb[i], 1, &cb[i]);

    const bool was = hooks::set_self_render(true);
    ID3D11SamplerState* ours[2] = {g.edge.Get(), g.tile.Get()};
    ctx->PSSetShader(g.fog[g.deep].Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 2, ours);
    for (int i = 0; i < 5; ++i) ctx->PSSetShaderResources(kSrv[i], 1, g.srv[i].GetAddressOf());
    for (int i = 0; i < 4; ++i) ctx->PSSetConstantBuffers(kCb[i], 1, g.cb[i].GetAddressOf());
    draw(arg);
    ID3D11SamplerState* theirs[2] = {smp[0].Get(), smp[1].Get()};
    ctx->PSSetSamplers(0, 2, theirs);
    for (int i = 0; i < 5; ++i) ctx->PSSetShaderResources(kSrv[i], 1, srv[i].GetAddressOf());
    for (int i = 0; i < 4; ++i)
        if (c1 && (first[i] || count[i] != 4096)) c1->PSSetConstantBuffers1(kCb[i], 1, cb[i].GetAddressOf(), &first[i], &count[i]);
        else ctx->PSSetConstantBuffers(kCb[i], 1, cb[i].GetAddressOf());
    hooks::set_self_render(was);
    ctx->PSSetShader(ps.Get(), nullptr, 0);             // last, and seen: the mod knows it again
    return true;
}

} // namespace

Pass pass_of(const void* bytecode, size_t len)
{
    const char* b = static_cast<const char*>(bytecode);
    if (!b || len < 64 || len > 32768) return Pass::None;
    auto has = [&](const char* s) { return std::search(b, b + len, s, s + strlen(s) + 1) != b + len; };
    if (has("g_txFogHeight")) return !has("g_txFogMask") || !has("g_vFrustumDirs") ? Pass::None : has("g_txHeightMap") ? Pass::WalkDeep : Pass::Walk;
    return has("g_txFogColor") && has("g_txFogMask") && has("g_txZ") ? Pass::Overlay : Pass::None;
}

void created(ID3D11Device* dev, ID3D11PixelShader* ps, Pass pass)
{
    for (int k = 0; k < 3; ++k)
        for (auto& e : g_known[k])
            if (e.load(std::memory_order_relaxed) == ps) e.store(nullptr);
    if (pass == Pass::None) return;
    for (auto& e : g_known[(int)pass - 1]) {
        void* none = nullptr;
        if (e.compare_exchange_strong(none, ps)) break;
    }
    std::lock_guard<std::mutex> l(g_lock);
    build(dev);
}

void bound(ID3D11PixelShader* ps)
{
    t_pass = Pass::None;
    if (!ps) return;
    for (int k = 0; k < 3; ++k)
        for (auto& e : g_known[k])
            if (e.load(std::memory_order_relaxed) == ps) { t_pass = Pass(k + 1); return; }
}

bool replace_draw(ID3D11DeviceContext* ctx, void (*draw)(void*), void* arg)
{
    if (t_pass == Pass::None) return false;
    std::lock_guard<std::mutex> l(g_lock);
    if (t_pass != Pass::Overlay) return listen(ctx, t_pass == Pass::WalkDeep) && g.works;
    const bool did = overlay(ctx, draw, arg);
    if (did != g.works) VRLOG("low fog: %s", did ? g.deep ? "ours, with headlights" : "ours" : "the game's own");
    return g.works = did;
}

} // namespace lowfog
