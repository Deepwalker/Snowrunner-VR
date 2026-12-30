#include "render/velocity_pass.hpp"
#include "render/mat4d.hpp"
#include "hooks/cbuffer_hook.h"
#include "xr/xr_mirror.h"
#include "common/log.h"

#include <windows.h>
#include <wrl/client.h>
#include <atomic>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;
using mat4d::M4;

namespace velocitypass {
namespace {

constexpr UINT kCamSize = 352, kOffPrev = 0xA0;   // CB_GLOBAL_CAMERA, cbuffer_hook.cpp
constexpr UINT kSlots = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;

struct Past {
    bool      valid = false, synched = false;
    int       eye = 0;
    uint32_t  build = 0, moment = 0;
    M4        view{};
    double    cam[3] = {};
    ULONGLONG tick = 0;
};

std::atomic<bool>     g_armed{false};
std::atomic<bool>     g_broken{false};
std::atomic<uint32_t> g_draws{0};
std::atomic<ID3D11Buffer*> g_virtSeen{nullptr};

SRWLOCK g_lock = SRWLOCK_INIT;      // everything below
ID3D11Resource*      g_target = nullptr;   // compared only
ComPtr<ID3D11Buffer> g_virt, g_copy;
ID3D11Device*        g_dev = nullptr;      // whose they are, not owned
Past                 g_last, g_ofEye[2];

// The velocity pass this thread is recording: its context, the game's buffer the
// copy was made from, and where the copy was put.
thread_local ID3D11DeviceContext* t_ctx = nullptr;
thread_local ID3D11Buffer*        t_from = nullptr;
thread_local bool                 t_ready = false;
thread_local bool                 t_vs[kSlots], t_ps[kSlots];

bool is_camera(ID3D11Buffer* b)
{
    D3D11_BUFFER_DESC d{};
    b->GetDesc(&d);
    return d.ByteWidth == kCamSize && (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER);
}

// Where this eye would have stood in the previous render. False = no telling;
// the game's own previous camera is then as good as any.
bool make_virt(Virt& out)
{
    xr::RenderInfo ri;
    float view[16], vp[16];
    if (!xr::render_in_progress(ri) || !hooks::main_camera_matrices(view, vp)) return false;
    const M4 V = mat4d::load(view), VP = mat4d::load(vp);
    M4 invV;
    if (!mat4d::inverse(V, invV)) return false;
    const double cam[3] = {invV.m[3], invV.m[7], invV.m[11]};

    AcquireSRWLockShared(&g_lock);
    const Past y = g_last, z = g_ofEye[ri.eye & 1];
    ReleaseSRWLockShared(&g_lock);
    const ULONGLONG now = GetTickCount64();
    if (!y.valid || now - y.tick > 200) return false;

    M4     R = y.view;                 // its rotation; the position is put in below
    double at[3] = {y.cam[0], y.cam[1], y.cam[2]};
    if (y.eye != (ri.eye & 1)) {
        const bool zOk = z.valid && now - z.tick <= 400;
        if (ri.synched && y.moment == ri.moment) {        // the pair's second eye: same instant
            R = V;
            for (int i = 0; i < 3; ++i) at[i] = cam[i];
        } else if (zOk && ri.synched) {                   // its first: this eye's last
            R = z.view;
            for (int i = 0; i < 3; ++i) at[i] = z.cam[i];
        } else if (zOk) {                                 // AER: halfway from its last to now
            for (int i = 0; i < 3; ++i) at[i] = 0.5 * (z.cam[i] + cam[i]);
        }
    }
    M4 v = R;
    for (int r = 0; r < 3; ++r)
        v.m[r * 4 + 3] = -(R.m[r * 4] * at[0] + R.m[r * 4 + 1] * at[1] + R.m[r * 4 + 2] * at[2]);
    const M4 P = mat4d::mul(VP, invV);
    const M4 all = mat4d::mul(P, v), rel = mat4d::relative_to(all, cam);
    M4 inv;
    if (!mat4d::inverse(rel, inv)) return false;
    mat4d::store(out.vp, all);
    mat4d::store(out.vpRel, rel);
    mat4d::store(out.invRel, inv);
    for (int i = 0; i < 3; ++i) {
        out.oHi[i] = (float)cam[i];
        out.oLo[i] = (float)(cam[i] - (double)out.oHi[i]);
    }
    out.oHi[3] = out.oLo[3] = 0.0f;
    out.build = ri.build;
    out.pad[0] = out.pad[1] = out.pad[2] = 0;
    return true;
}

// The camera buffer as the game filled it, on the GPU's own timeline, with only
// the previous camera replaced.
bool make_copy(ID3D11DeviceContext* ctx, ID3D11Buffer* from)
{
    Virt v;
    if (!make_virt(v)) return false;
    ComPtr<ID3D11Buffer> virt, copy;
    AcquireSRWLockShared(&g_lock);
    virt = g_virt; copy = g_copy;
    ReleaseSRWLockShared(&g_lock);
    if (!virt || !copy) return false;
    ctx->UpdateSubresource(virt.Get(), 0, nullptr, &v, 0, 0);
    ctx->CopyResource(copy.Get(), from);
    const D3D11_BOX box{0, 0, 0, sizeof(v.vp), 1, 1};
    ctx->CopySubresourceRegion(copy.Get(), 0, kOffPrev, 0, 0, virt.Get(), 0, &box);
    g_virtSeen.store(virt.Get(), std::memory_order_release);
    return true;
}

void put_back(ID3D11DeviceContext* ctx)
{
    if (t_from) {
        ID3D11Buffer* copy = g_copy.Get();
        for (UINT i = 0; i < kSlots; ++i) {
            if (t_vs[i]) {
                ComPtr<ID3D11Buffer> b;
                ctx->VSGetConstantBuffers(i, 1, &b);
                if (b.Get() == copy) ctx->VSSetConstantBuffers(i, 1, &t_from);
            }
            if (t_ps[i]) {
                ComPtr<ID3D11Buffer> b;
                ctx->PSGetConstantBuffers(i, 1, &b);
                if (b.Get() == copy) ctx->PSSetConstantBuffers(i, 1, &t_from);
            }
            t_vs[i] = t_ps[i] = false;
        }
        t_from->Release();
        t_from = nullptr;
    }
    t_ctx = nullptr;
    t_ready = false;
}

} // namespace

void on_targets(ID3D11DeviceContext* ctx, UINT n, ID3D11RenderTargetView* const* rtvs)
{
    if (n > D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) return;   // "keep the targets as they are"
    if (t_ctx == ctx) put_back(ctx);
    if (!g_armed.load(std::memory_order_relaxed) || !rtvs) return;
    for (UINT i = 0; i < n; ++i) {
        if (!rtvs[i]) continue;
        ComPtr<ID3D11Resource> r;
        rtvs[i]->GetResource(&r);
        if (r.Get() != g_target) continue;
        if (t_ctx) {               // another context's pass, never closed on this thread
            if (t_from) { t_from->Release(); t_from = nullptr; }
            std::memset(t_vs, 0, sizeof(t_vs)); std::memset(t_ps, 0, sizeof(t_ps));
        }
        t_ctx = ctx;
        t_ready = false;
        return;
    }
}

void before_draw(ID3D11DeviceContext* ctx)
{
    if (t_ctx != ctx || !ctx) return;
    ID3D11Buffer* vs[kSlots] = {};
    ID3D11Buffer* ps[kSlots] = {};
    ctx->VSGetConstantBuffers(0, kSlots, vs);
    ctx->PSGetConstantBuffers(0, kSlots, ps);
    ID3D11Buffer* const copy = g_copy.Get();
    bool given = false;
    auto look = [&](ID3D11Buffer** b, bool* mark, bool vertex) {
        for (UINT i = 0; i < kSlots; ++i) {
            if (!b[i]) continue;
            if (b[i] == copy) { given = true; continue; }
            if (!is_camera(b[i])) continue;
            if (!t_ready || t_from != b[i]) {
                if (t_from && t_from != b[i]) continue;   // a second camera: not the main view's
                if (!make_copy(ctx, b[i])) continue;
                if (!t_from) { t_from = b[i]; t_from->AddRef(); }
                t_ready = true;
            }
            ID3D11Buffer* mine = g_copy.Get();
            if (vertex) ctx->VSSetConstantBuffers(i, 1, &mine);
            else        ctx->PSSetConstantBuffers(i, 1, &mine);
            mark[i] = true;
            given = true;
        }
    };
    look(vs, t_vs, true);
    look(ps, t_ps, false);
    for (UINT i = 0; i < kSlots; ++i) { if (vs[i]) vs[i]->Release(); if (ps[i]) ps[i]->Release(); }
    if (given) g_draws.fetch_add(1, std::memory_order_relaxed);
}

void resolved(ID3D11Device* dev, ID3D11Resource* velocity, uint32_t build, int eye,
              uint32_t moment, bool synched, const double view[16], const double cam[3])
{
    AcquireSRWLockExclusive(&g_lock);
    if (dev && dev != g_dev) {
        g_dev = dev;
        g_virt.Reset(); g_copy.Reset();
        D3D11_BUFFER_DESC d{};
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        d.ByteWidth = sizeof(Virt);
        dev->CreateBuffer(&d, nullptr, &g_virt);
        d.ByteWidth = kCamSize;
        dev->CreateBuffer(&d, nullptr, &g_copy);
        g_last = Past{}; g_ofEye[0] = g_ofEye[1] = Past{};
        VRLOG("velocity pass: %s", g_virt && g_copy
              ? "the truck's motion will be measured from the eye being drawn"
              : "no buffers -- the game's vectors are used as they come");
    }
    g_target = velocity;
    Past p;
    p.valid = true; p.synched = synched; p.eye = eye & 1; p.build = build; p.moment = moment;
    for (int i = 0; i < 16; ++i) p.view.m[i] = view[i];
    for (int i = 0; i < 3; ++i) p.cam[i] = cam[i];
    p.tick = GetTickCount64();
    g_last = p;
    g_ofEye[p.eye] = p;
    const bool can = g_virt && g_copy;
    ReleaseSRWLockExclusive(&g_lock);
    g_armed.store(can && !g_broken.load(), std::memory_order_relaxed);
}

void stand_down() { g_armed.store(false, std::memory_order_relaxed); }

void give_up(const char* why)
{
    if (g_broken.exchange(true)) return;
    g_armed.store(false);
    VRLOG("velocity pass: OFF for this session -- %s", why);
}

ID3D11Buffer* virt_buffer() { return g_virtSeen.load(std::memory_order_acquire); }
uint32_t take_draws() { return g_draws.exchange(0, std::memory_order_relaxed); }

} // namespace velocitypass
