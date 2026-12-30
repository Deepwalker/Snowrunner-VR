#include "hooks/foliage_fade.h"
#include "hooks/ground_shader.h"   // dxbc_checksum
#include "hooks/frustum_dirs.h"
#include "common/log.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace hooks {
namespace {

constexpr int kIdxCreateVertexShader = 12;
using PFN_CreateVertexShader = HRESULT(STDMETHODCALLTYPE*)(
    ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
PFN_CreateVertexShader real_CreateVertexShader = nullptr;

uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

HRESULT STDMETHODCALLTYPE Detour_CreateVertexShader(ID3D11Device* dev, const void* bytecode, SIZE_T len,
                                                    ID3D11ClassLinkage* linkage, ID3D11VertexShader** out)
{
    std::vector<uint8_t> own;
    if (out && fade_patch(bytecode, len, own)) {
        const HRESULT hr = real_CreateVertexShader(dev, own.data(), own.size(), linkage, out);
        static std::atomic<int> s_n{0};
        const int n = s_n.fetch_add(1) + 1;
        const bool ok = SUCCEEDED(hr) && *out;
        if (!ok || n == 1 || n == 15)
            VRLOG("foliage: shader %d %s", n, ok ? "fades by distance alone" : "REFUSED -- the game's own is used");
        if (ok) return hr;
    }
    else if (out && frustum_patch(bytecode, len, own)) {
        const HRESULT hr = real_CreateVertexShader(dev, own.data(), own.size(), linkage, out);
        const bool ok = SUCCEEDED(hr) && *out;
        VRLOG("frustum: vertex shader %s", ok ? "goes by the picture's own lean" : "REFUSED -- the game's own is used");
        if (ok) return hr;
    }
    return real_CreateVertexShader(dev, bytecode, len, linkage, out);
}

} // namespace

bool fade_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out)
{
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    if (!b || len < 64 || len > 65536 || memcmp(b, "DXBC", 4) || rd(b + 24) != len) return false;
    const uint32_t chunks = rd(b + 28);
    if (chunks > 16 || 32 + 4 * (size_t)chunks > len) return false;
    size_t code = 0;
    bool named = false;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        if (o + 8 > len || o + 8 + (size_t)rd(b + o + 4) > len) return false;
        if (!memcmp(b + o, "SHEX", 4) || !memcmp(b + o, "SHDR", 4)) code = o;
        if (!memcmp(b + o, "RDEF", 4)) {
            static const char kName[] = "g_fNearClipMaxDist";
            const uint8_t *p = b + o + 8, *e = p + rd(b + o + 4);
            named = std::search(p, e, kName, kName + sizeof(kName)) != e;
        }
    }
    if (!named || !code) return false;

    const uint32_t bytes = rd(b + code + 4), n = rd(b + code + 12);
    if (n < 2 || 4 * (size_t)n > bytes || (rd(b + code + 8) >> 16) != 1) return false;   // 1: a vertex shader
    std::vector<uint32_t> w(n);
    memcpy(w.data(), b + code + 8, 4 * (size_t)n);

    // add ..., l(6): the plain distance. mad ..., l(6), ...: the circle, onto it. Then, at
    // most four instructions on, mad ..., l(16), ...: the leaf's own softness. The root
    // in front of them is no use as a mark, the compiler moves it about.
    constexpr uint32_t kAdd = 0, kMad = 50, kCustom = 53;
    constexpr uint32_t kScalar = 0x4001, kSix = 0x40C00000, kSixteen = 0x41800000;
    size_t six = 0, cand = 0;
    int since = 0, found = 0;
    bool plain = false;
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == kCustom ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;
        if (!l || i + l > n) return false;
        auto literal = [&](uint32_t v) -> size_t {
            for (size_t j = i + 1; j + 1 < i + l; ++j)
                if (w[j] == kScalar && w[j + 1] == v) return j + 1;
            return 0;
        };
        ++since;
        if (op == kAdd && literal(kSix)) plain = true;
        if (op == kMad) {
            if (const size_t at = plain ? literal(kSix) : 0) { cand = at; since = 0; }
            else if (cand && since <= 5 && literal(kSixteen)) { six = cand; cand = 0; ++found; }
        }
        i += l;
    }
    if (found != 1) return false;   // none, or not the shader this knows

    out.assign(b, b + len);
    memset(out.data() + code + 8 + 4 * six, 0, 4);
    uint32_t sum[4];
    dxbc_checksum(out.data(), out.size(), sum);
    memcpy(out.data() + 4, sum, 16);
    return true;
}

bool install_foliage_fade(IDXGISwapChain* swapchain)
{
    static std::atomic<bool> installed{false};
    bool expected = false;
    if (!installed.compare_exchange_strong(expected, true)) return true;
    ComPtr<ID3D11Device> dev;
    if (!swapchain || FAILED(swapchain->GetDevice(__uuidof(ID3D11Device), (void**)&dev))) {
        installed = false;
        return false;
    }
    void* target = (*reinterpret_cast<void***>(dev.Get()))[kIdxCreateVertexShader];
    const MH_STATUS c = MH_CreateHook(target, reinterpret_cast<void*>(&Detour_CreateVertexShader),
                                      reinterpret_cast<void**>(&real_CreateVertexShader));
    const MH_STATUS e = c == MH_OK || c == MH_ERROR_ALREADY_CREATED ? MH_EnableHook(target) : c;
    const bool ok = e == MH_OK || e == MH_ERROR_ENABLED;
    VRLOG("foliage: CreateVertexShader hook %s", ok ? "ok" : "FAILED -- the game's own fade stays");
    return ok;
}

} // namespace hooks
