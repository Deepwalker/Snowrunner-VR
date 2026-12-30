#include "hooks/texture_detail.h"
#include "hooks/ground_shader.h"
#include "hooks/tree_shader.h"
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
#include <cstdlib>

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
    bool     flat = false;          // for the far trees' slot: their sampler does not tile
    float    bias = 0.0f;
    uint32_t count = 0, biased = 0;
    Slot     slot[kSlots];
};
std::atomic<Table*> g_table{nullptr};   // null = pass everything through
// The same for the ground's own two slots (ground_shader.h). Null = as the game has it.
std::atomic<Table*> g_groundColour{nullptr}, g_groundRelief{nullptr};
std::atomic<float>  g_groundColourBias{0.0f}, g_groundReliefBias{0.0f};
// And for the trees: what their needles are cut out by, and the far ones' pictures.
std::atomic<Table*> g_leaf{nullptr}, g_far{nullptr};
std::atomic<float>  g_trees{0.0f};   // config is authoritative
constexpr float kLeafMost = -1.8f, kFarMost = -0.9f;   // at 1; measured, see tree_shader.h
constexpr UINT  kFarTrees = 4;                         // s4: Billboards.fxs and nothing else
constexpr int kMaxTables = 128;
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

bool material_sampler(const D3D11_SAMPLER_DESC& d, bool any = false)
{
    if (D3D11_DECODE_FILTER_REDUCTION(d.Filter) != D3D11_FILTER_REDUCTION_TYPE_STANDARD) return false;
    const bool mips = D3D11_DECODE_IS_ANISOTROPIC_FILTER(d.Filter) ||
                      D3D11_DECODE_MIP_FILTER(d.Filter) == D3D11_FILTER_TYPE_LINEAR;
    return mips && d.MaxLOD > d.MinLOD && d.MaxLOD > 0.0f &&
           (any || (tiles(d.AddressU) && tiles(d.AddressV)));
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
        const bool take = !mine && material_sampler(d, t->flat);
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
                  use == s ? "left alone" : t->flat ? "biased, far trees" : "biased");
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
    if (!samplers || !count || first + count > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        fn(ctx, first, count, samplers);
        return;
    }
    Table* t = g_table.load(std::memory_order_acquire);
    ID3D11SamplerState* mine[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    // The ground's two slots follow the game's s10. Nothing in the game binds them,
    // so in a range that reaches over them they are ours to fill -- unless they come
    // filled, which is the mod's own state backup putting everything back: then they
    // go through as they are, not sharpened like the rest.
    Table* flat = g_far.load(std::memory_order_acquire);
    for (UINT i = 0; i < count; ++i) {
        const UINT slot = first + i;
        const bool own = slot == kGroundColour || slot == kGroundRelief || slot == kLeafCut;
        Table* use = slot == kFarTrees && flat ? flat : t;
        mine[i] = use && samplers[i] && !own ? instead_of(use, samplers[i]) : samplers[i];
    }

    const auto has = [&](UINT slot) { return slot >= first && slot < first + count; };
    ID3D11SamplerState* shared = has(kGroundShared) ? samplers[kGroundShared - first] : nullptr;
    ID3D11SamplerState* two[2] = {};
    if (shared) {
        Table* c = g_groundColour.load(std::memory_order_acquire);
        Table* r = g_groundRelief.load(std::memory_order_acquire);
        two[0] = c ? instead_of(c, shared) : shared;
        two[1] = r ? instead_of(r, shared) : shared;
    } else if ((has(kGroundColour) && !samplers[kGroundColour - first]) ||
               (has(kGroundRelief) && !samplers[kGroundRelief - first])) {
        ctx->PSGetSamplers(kGroundColour, 2, two);
        for (ID3D11SamplerState* s : two) if (s) s->Release();   // the context still holds them
    }
    for (UINT i = 0; i < 2; ++i)
        if (two[i] && has(kGroundColour + i) && !samplers[kGroundColour + i - first])
            mine[kGroundColour + i - first] = two[i];
    // The needles' slot follows the game's s5 the same way.
    ID3D11SamplerState* needles = has(kLeafShared) ? samplers[kLeafShared - first] : nullptr;
    ID3D11SamplerState* cut = nullptr;
    if (needles) {
        Table* l = g_leaf.load(std::memory_order_acquire);
        cut = l ? instead_of(l, needles) : mine[kLeafShared - first];
    } else if (has(kLeafCut) && !samplers[kLeafCut - first]) {
        ctx->PSGetSamplers(kLeafCut, 1, &cut);
        if (cut) cut->Release();   // the context still holds it
    }
    if (cut && has(kLeafCut) && !samplers[kLeafCut - first]) mine[kLeafCut - first] = cut;

    fn(ctx, first, count, mine);
    if (shared) ground_bind(ctx);
    if (shared && !has(kGroundColour) && !has(kGroundRelief)) fn(ctx, kGroundColour, 2, two);
    if (needles && !has(kLeafCut)) fn(ctx, kLeafCut, 1, &cut);
}

Table* table_for(int milli, bool flat = false)
{
    for (int i = 0; i < g_tableCount; ++i)
        if (g_tables[i]->milli == milli && g_tables[i]->flat == flat) return g_tables[i];
    if (g_tableCount == kMaxTables) {                    // out of new ones: the nearest of its kind
        Table* best = nullptr;
        for (Table* t : g_tables)
            if (t->flat == flat && (!best || std::abs(t->milli - milli) < std::abs(best->milli - milli))) best = t;
        return best;
    }
    Table* t = new Table;
    t->milli = milli;
    t->flat = flat;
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
    ground_volume_start(dev.Get());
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
    if (ok && (!tDef || tDef == tImm)) real_def = real_imm;
    VRLOG("texture detail: PSSetSamplers hook %s", ok ? "ok" : "FAILED -- textures as the game has them");
    if (!ok) real_imm = nullptr;
    return ok;
}

bool ground_samplers_ready() { return real_imm && real_def; }

void set_ground_bias(float colour, float relief)
{
    if (colour > -9.0f) g_groundColourBias.store((std::min)(3.0f, (std::max)(-3.0f, colour)));
    if (relief > -9.0f) g_groundReliefBias.store((std::min)(3.0f, (std::max)(-3.0f, relief)));
}

void texture_detail_on_present()
{
    if (!real_imm) return;
    {
        static int s_c = 0, s_r = 0;
        const int c = (int)std::lround(g_groundColourBias.load() * 20.0f) * 50;
        const int r = (int)std::lround(g_groundReliefBias.load() * 20.0f) * 50;
        if (c != s_c || r != s_r) {
            s_c = c; s_r = r;
            g_groundColour.store(c ? table_for(c) : nullptr, std::memory_order_release);
            g_groundRelief.store(r ? table_for(r) : nullptr, std::memory_order_release);
            VRLOG("texture detail: the ground's own mip bias: colour %.2f, relief %.2f", c / 1000.0f, r / 1000.0f);
        }
    }
    float bias = 0.0f;
    uint32_t rw = 0, rh = 0, ow = 0, oh = 0;
    if (dlss::mode() != dlss::kOff && xr::xr_session_running() && xr::render_canvas_wh(rw, rh)) {
        const float ratio = (xr::upscale_canvas(ow, oh) && ow) ? (float)rw / (float)ow : 1.0f;
        bias = std::log2((std::min)(1.0f, ratio)) * g_amount.load(std::memory_order_relaxed);
    }
    {
        // The trees': the bias of everything else, and more.
        const float a = xr::xr_session_running() ? g_trees.load(std::memory_order_relaxed) : 0.0f;
        const int l = (int)std::lround((bias + kLeafMost * a) * 20.0f) * 50;
        const int f = (int)std::lround((bias + kFarMost * a) * 20.0f) * 50;
        static int s_l = 0, s_f = 0;
        if (l != s_l || f != s_f) {
            s_l = l; s_f = f;
            g_leaf.store(l < 0 ? table_for(l) : nullptr, std::memory_order_release);
            g_far.store(f < 0 ? table_for(f, true) : nullptr, std::memory_order_release);
            VRLOG("texture detail: trees %.0f%%: needles cut at mip bias %.2f, far trees %.2f", a * 100.0f,
                  l / 1000.0f, f / 1000.0f);
        }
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

float tree_detail() { return g_trees.load(); }
void  set_tree_detail(float amount)
{
    g_trees.store((std::max)(0.0f, (std::min)(1.0f, amount)));
}

} // namespace hooks
