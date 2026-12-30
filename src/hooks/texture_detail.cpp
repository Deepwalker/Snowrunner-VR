#include "hooks/texture_detail.h"
#include "render/dlss.hpp"
#include "xr/xr_mirror.h"
#include "common/log.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

using Microsoft::WRL::ComPtr;

namespace hooks {
namespace {

constexpr int kIdxPSSetSamplers = 10;   // ID3D11DeviceContext vtable

using PFN_PSSetSamplers = void(STDMETHODCALLTYPE*)(
    ID3D11DeviceContext*, UINT, UINT, ID3D11SamplerState* const*);
// Distinct vtables for the two context kinds -- see the note in ui_hook.cpp.
PFN_PSSetSamplers real_imm = nullptr, real_def = nullptr;

std::atomic<float> g_amount{0.0f};   // config is authoritative

// ONE TABLE PER BIAS, game sampler -> what to bind instead. Read without a lock
// from every thread that records: a key is published only after its value, and
// nothing is ever removed. The table holds a reference on each key, so its
// address cannot come back as another sampler. A new bias -- a mode picked in the
// menu -- starts a new table and leaves the old one to whoever is still reading
// it; the last few are kept and found again, so dragging a slider does not pile
// them up.
constexpr uint32_t kSlots = 512;   // power of two; the game makes a few dozen
struct Slot {
    std::atomic<ID3D11SamplerState*> key{nullptr};
    ID3D11SamplerState*              use = nullptr;
};
struct Table {
    int      milli = 0;            // the bias, in thousandths
    float    bias = 0.0f;
    uint32_t count = 0, biased = 0;
    Slot     slot[kSlots];
};
std::atomic<Table*> g_table{nullptr};   // null = pass everything through
constexpr int kMaxTables = 64;
Table* g_tables[kMaxTables] = {};
int    g_tableCount = 0;
SRWLOCK g_lock = SRWLOCK_INIT;

// On the copies, so that one handed back to PSSetSamplers -- the mod's own state
// backup does that around the upscaler -- is not biased a second time.
constexpr GUID kMine = {0x5b1f7c02, 0x3d0e, 0x4a53, {0x9c, 0x41, 0x0e, 0x77, 0x5a, 0x21, 0xd3, 0x64}};

uint32_t slot_of(const void* p)
{
    uint64_t v = reinterpret_cast<uintptr_t>(p) >> 4;
    v *= 0x9E3779B97F4A7C15ull;
    return uint32_t(v >> 40) & (kSlots - 1);
}

bool tiles(D3D11_TEXTURE_ADDRESS_MODE m)
{
    return m == D3D11_TEXTURE_ADDRESS_WRAP || m == D3D11_TEXTURE_ADDRESS_MIRROR;
}

bool material_sampler(const D3D11_SAMPLER_DESC& d)
{
    if (D3D11_DECODE_FILTER_REDUCTION(d.Filter) != D3D11_FILTER_REDUCTION_TYPE_STANDARD) return false;
    const bool mips = D3D11_DECODE_IS_ANISOTROPIC_FILTER(d.Filter) ||
                      D3D11_DECODE_MIP_FILTER(d.Filter) == D3D11_FILTER_TYPE_LINEAR;
    return mips && d.MaxLOD > d.MinLOD && d.MaxLOD > 0.0f && tiles(d.AddressU) && tiles(d.AddressV);
}

// First sight of a sampler: decide, and remember.
ID3D11SamplerState* learn(Table* t, ID3D11SamplerState* s)
{
    ID3D11SamplerState* use = s;
    AcquireSRWLockExclusive(&g_lock);
    uint32_t i = slot_of(s);
    for (uint32_t n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
        ID3D11SamplerState* k = t->slot[i].key.load(std::memory_order_relaxed);
        if (k == s) { use = t->slot[i].use; ReleaseSRWLockExclusive(&g_lock); return use; }
        if (!k) break;
    }
    if (t->count < kSlots / 2 && !t->slot[i].key.load(std::memory_order_relaxed)) {
        D3D11_SAMPLER_DESC d{};
        s->GetDesc(&d);
        BYTE tag = 0;
        UINT size = sizeof(tag);
        const bool mine = SUCCEEDED(s->GetPrivateData(kMine, &size, &tag)) && size == sizeof(tag);
        const bool take = !mine && material_sampler(d);
        if (take) {
            ComPtr<ID3D11Device> dev;
            s->GetDevice(&dev);
            D3D11_SAMPLER_DESC b = d;
            b.MipLODBias = (std::max)(-15.0f, d.MipLODBias + t->bias);
            ID3D11SamplerState* copy = nullptr;
            if (dev && SUCCEEDED(dev->CreateSamplerState(&b, &copy)) && copy) {
                tag = 1;
                copy->SetPrivateData(kMine, sizeof(tag), &tag);
                use = copy;                  // the table's reference, kept for good
                ++t->biased;
            }
        }
        static std::atomic<int> s_logged{0};
        if (!mine && s_logged.fetch_add(1) < 48)
            VRLOG("texture detail: game sampler filter 0x%02X aniso %u address %d/%d LOD %.1f..%.1f "
                  "bias %.2f -- %s", (unsigned)d.Filter, d.MaxAnisotropy, (int)d.AddressU,
                  (int)d.AddressV, d.MinLOD, d.MaxLOD, d.MipLODBias,
                  use != s ? "biased" : "left alone");
        s->AddRef();
        t->slot[i].use = use;
        t->slot[i].key.store(s, std::memory_order_release);
        ++t->count;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return use;
}

ID3D11SamplerState* instead_of(Table* t, ID3D11SamplerState* s)
{
    uint32_t i = slot_of(s);
    for (uint32_t n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
        ID3D11SamplerState* k = t->slot[i].key.load(std::memory_order_acquire);
        if (k == s) return t->slot[i].use;
        if (!k) break;
    }
    return learn(t, s);
}

template <bool Imm>
void STDMETHODCALLTYPE Detour_PSSetSamplers(ID3D11DeviceContext* ctx, UINT first, UINT count,
                                            ID3D11SamplerState* const* samplers)
{
    const PFN_PSSetSamplers fn = Imm ? real_imm : real_def;
    Table* t = g_table.load(std::memory_order_acquire);
    if (!t || !samplers || !count || count > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        fn(ctx, first, count, samplers);
        return;
    }
    ID3D11SamplerState* mine[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    for (UINT i = 0; i < count; ++i) mine[i] = samplers[i] ? instead_of(t, samplers[i]) : nullptr;
    fn(ctx, first, count, mine);
}

Table* table_for(int milli)
{
    for (int i = 0; i < g_tableCount; ++i)
        if (g_tables[i]->milli == milli) return g_tables[i];
    if (g_tableCount == kMaxTables) return g_tables[kMaxTables - 1];
    Table* t = new Table;
    t->milli = milli;
    t->bias = (float)milli / 1000.0f;
    return g_tables[g_tableCount++] = t;
}

} // namespace

bool install_texture_detail(IDXGISwapChain* swapchain)
{
    static std::atomic<bool> tried{false};
    if (tried.exchange(true)) return real_imm != nullptr;

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> imm, def;
    if (!swapchain || FAILED(swapchain->GetDevice(__uuidof(ID3D11Device), (void**)&dev))) {
        tried = false;
        return false;
    }
    dev->GetImmediateContext(&imm);
    dev->CreateDeferredContext(0, &def);
    auto hook = [](void* target, void* detour, void** orig) {
        return MH_CreateHook(target, detour, orig) == MH_OK && MH_EnableHook(target) == MH_OK;
    };
    void* tImm = (*reinterpret_cast<void***>(imm.Get()))[kIdxPSSetSamplers];
    void* tDef = def ? (*reinterpret_cast<void***>(def.Get()))[kIdxPSSetSamplers] : nullptr;
    // One function behind both vtables needs, and allows, one hook.
    bool ok = hook(tImm, reinterpret_cast<void*>(&Detour_PSSetSamplers<true>),
                   reinterpret_cast<void**>(&real_imm));
    if (ok && tDef && tDef != tImm)
        ok = hook(tDef, reinterpret_cast<void*>(&Detour_PSSetSamplers<false>),
                  reinterpret_cast<void**>(&real_def));
    VRLOG("texture detail: PSSetSamplers hook %s", ok ? "ok" : "FAILED -- textures as the game has them");
    if (!ok) real_imm = nullptr;
    return ok;
}

void texture_detail_on_present()
{
    if (!real_imm) return;
    float bias = 0.0f;
    uint32_t rw = 0, rh = 0, ow = 0, oh = 0;
    if (dlss::mode() != dlss::kOff && xr::xr_session_running() && xr::render_canvas_wh(rw, rh)) {
        const float ratio = (xr::upscale_canvas(ow, oh) && ow) ? (float)rw / (float)ow : 1.0f;
        bias = std::log2((std::min)(1.0f, ratio)) * g_amount.load(std::memory_order_relaxed);
    }
    const int milli = (int)std::lround(bias * 20.0f) * 50;   // steps of 0.05
    static int s_milli = 0;
    if (milli == s_milli) return;
    s_milli = milli;
    g_table.store(milli < 0 ? table_for(milli) : nullptr, std::memory_order_release);
    VRLOG("texture detail: mip bias %.2f (game %ux%u, shown %ux%u)", milli / 1000.0f, rw, rh,
          ow ? ow : rw, oh ? oh : rh);
}

float texture_detail() { return g_amount.load(); }
void  set_texture_detail(float amount)
{
    g_amount.store((std::max)(0.0f, (std::min)(1.0f, amount)));
}

} // namespace hooks
