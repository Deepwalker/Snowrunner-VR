#include "hooks/ground_shader.h"
#include "hooks/ground_volume.h"
#include "common/log.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace hooks {
namespace {

uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
void     wr(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

bool contains(const uint8_t* p, size_t n, const char* s)
{
    const size_t m = strlen(s);
    while (n >= m) {
        const uint8_t* q = static_cast<const uint8_t*>(memchr(p, s[0], n - m + 1));
        if (!q) return false;
        if (!memcmp(q, s, m)) return true;
        n -= (size_t)(q - p) + 1;
        p = q + 1;
    }
    return false;
}

void md5_block(uint32_t st[4], const uint8_t* b)
{
    static const uint32_t K[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static const uint8_t R[16] = {7,12,17,22, 5,9,14,20, 4,11,16,23, 6,10,15,21};
    uint32_t a = st[0], q = st[1], c = st[2], d = st[3];
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t f, g;
        if (i < 16)      { f = (q & c) | (~q & d); g = i; }
        else if (i < 32) { f = (d & q) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = q ^ c ^ d;          g = (3 * i + 5) & 15; }
        else             { f = c ^ (q | ~d);       g = (7 * i) & 15; }
        const uint32_t x = a + f + K[i] + rd(b + 4 * g), r = R[(i / 16) * 4 + (i & 3)];
        a = d; d = c; c = q;
        q += (x << r) | (x >> (32 - r));
    }
    st[0] += a; st[1] += q; st[2] += c; st[3] += d;
}

// {1C0D7A5E-...}: on every shader rewritten here.
constexpr GUID kGround = {0x1c0d7a5e, 0x82b1, 0x4f66, {0xa3, 0x5d, 0x19, 0xe4, 0x70, 0x2b, 0xc8, 0x0f}};

std::atomic<float> g_amount{0.0f};     // config is authoritative
std::atomic<float> g_height{0.16f}, g_far{25.0f}, g_cavity{0.5f}, g_lod{0.0f}, g_steps{16.0f}, g_grain{0.09f};
ID3D11Buffer* g_volCb = nullptr;       // b13; made once, kept

GroundVolumeCb volume_now()
{
    GroundVolumeCb c;
    const float a = g_amount.load(), reach = g_far.load();
    c.height = g_height.load() * a;
    c.farEnd = reach;
    c.fadeInv = 1.0f / (std::max)(1.0f, reach * 0.4f);
    c.cavity = g_cavity.load() * (std::min)(1.0f, a);
    c.step = 1.0f / g_steps.load();
    c.lod = 11.0f + g_lod.load();
    return c;
}

std::atomic<bool> g_ask{false};
ComPtr<ID3D11Buffer> g_cb;            // written by the draw that answers, read on Present
std::atomic<int>  g_cbAge{-1};        // Presents since the copy was recorded

} // namespace

// MD5 with a layout of its own for the last block: the length first, then the data.
void dxbc_checksum(const uint8_t* dxbc, size_t len, uint32_t st[4])
{
    st[0] = 0x67452301; st[1] = 0xefcdab89; st[2] = 0x98badcfe; st[3] = 0x10325476;
    const uint8_t* p = dxbc + 20;
    const uint32_t n = (uint32_t)(len - 20), rest = n & 63;
    for (uint32_t i = 0; i + 64 <= n; i += 64) md5_block(st, p + i);
    const uint8_t* tail = p + (n - rest);
    uint8_t b[64]{};
    if (rest >= 56) {
        memcpy(b, tail, rest);
        b[rest] = 0x80;
        md5_block(st, b);
        memset(b, 0, sizeof(b));
        wr(b, n * 8);
    } else {
        wr(b, n * 8);
        memcpy(b + 4, tail, rest);
        b[4 + rest] = 0x80;
    }
    wr(b + 60, (n * 2) | 1);
    md5_block(st, b);
}

bool ground_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out, bool* volume)
{
    if (volume) *volume = false;
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    if (!b || len < 64 || memcmp(b, "DXBC", 4) || rd(b + 24) != len) return false;
    const uint32_t chunks = rd(b + 28);
    if (chunks > 16 || 32 + 4 * (size_t)chunks > len) return false;
    size_t code = 0;
    bool terrain = false;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        if (o + 8 > len || o + 8 + (size_t)rd(b + o + 4) > len) return false;
        if (!memcmp(b + o, "RDEF", 4)) terrain = contains(b + o + 8, rd(b + o + 4), "g_txTerrainAlbedoLayer1");
        if (!memcmp(b + o, "SHEX", 4) || !memcmp(b + o, "SHDR", 4)) code = o;
    }
    if (!terrain || !code) return false;

    const uint32_t bytes = rd(b + code + 4), n = rd(b + code + 12);   // n: tokens, version and length included
    if (n < 2 || 4 * (size_t)n > bytes || (rd(b + code + 8) >> 16) != 0) return false;   // 0: a pixel shader
    std::vector<uint32_t> w(n);
    memcpy(w.data(), b + code + 8, 4 * (size_t)n);

    size_t dcl = 0;
    int colour = 0, relief = 0;
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == 53 ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;   // 53: custom data
        if (!l || i + l > n) return false;
        if (op == 90 && l == 3) {                                       // dcl_sampler
            if (w[i + 2] == kGroundShared) dcl = i;
            if (w[i + 2] == kGroundColour || w[i + 2] == kGroundRelief) return false;
        }
        if (op >= 69 && op <= 74) {                                     // the sample family
            size_t j = i + 1, sampler = 0;
            uint32_t tex = ~0u;
            for (uint32_t t = w[i]; t >> 31 && j < i + l;) t = w[j++];  // extended opcode
            while (j < i + l) {
                const uint32_t k = w[j++], type = (k >> 12) & 0xff, dim = (k >> 20) & 3;
                for (uint32_t e = k; e >> 31 && j < i + l;) e = w[j++];
                if (type == 4) { j += (k & 3) == 2 ? 4 : 1; continue; } // immediate
                if (dim && (k >> 22) & 7) return false;                 // an index that is computed
                if (j + dim > i + l) return false;
                if (type == 7 && dim) tex = w[j];
                if (type == 6 && dim) sampler = j;
                j += dim;
            }
            if (tex >= 30 && tex <= 41) {
                if (op != 69 || !sampler || w[sampler] != kGroundShared) return false;
                w[sampler] = tex < 36 ? kGroundColour : kGroundRelief;
                ++(tex < 36 ? colour : relief);
            }
        }
        i += l;
    }
    if (!dcl || !colour || !relief) return false;

    const uint32_t extra[6] = {w[dcl], w[dcl + 1], kGroundColour, w[dcl], w[dcl + 1], kGroundRelief};
    w.insert(w.begin() + (ptrdiff_t)dcl + 3, extra, extra + 6);
    w[1] = n + 6;
    const bool deep = ground_add_volume(w, ground_layout(b, len));
    if (volume) *volume = deep;

    const size_t head = code + 8, after = head + bytes, grow = 4 * (w.size() - n);
    out.resize(len + grow);
    memcpy(out.data(), b, head);
    memcpy(out.data() + head, w.data(), 4 * w.size());
    const size_t pad = bytes - 4 * (size_t)n;
    memcpy(out.data() + head + 4 * w.size(), b + head + 4 * (size_t)n, pad);
    memcpy(out.data() + after + grow, b + after, len - after);
    wr(out.data() + code + 4, bytes + (uint32_t)grow);
    wr(out.data() + 24, (uint32_t)(len + grow));
    for (uint32_t i = 0; i < chunks; ++i) {
        const uint32_t o = rd(b + 32 + 4 * i);
        if (o > code) wr(out.data() + 32 + 4 * i, o + (uint32_t)grow);
    }
    uint32_t sum[4];
    dxbc_checksum(out.data(), out.size(), sum);
    memcpy(out.data() + 4, sum, 16);
    return true;
}

void ground_mark(ID3D11PixelShader* ps)
{
    const BYTE one = 1;
    ps->SetPrivateData(kGround, sizeof(one), &one);
}

void ground_ask_info() { g_ask.store(true, std::memory_order_relaxed); }

void ground_before_draw(ID3D11DeviceContext* ctx)
{
    if (!g_ask.load(std::memory_order_relaxed)) return;
    ComPtr<ID3D11PixelShader> ps;
    ctx->PSGetShader(&ps, nullptr, nullptr);
    BYTE one = 0;
    UINT size = sizeof(one);
    if (!ps || FAILED(ps->GetPrivateData(kGround, &size, &one)) || !one) return;
    if (!g_ask.exchange(false)) return;

    ID3D11ShaderResourceView* v[12] = {};
    ctx->PSGetShaderResources(30, 12, v);
    char line[512] = {};
    int at = 0;
    for (int i = 0; i < 12; ++i) {
        if (!v[i]) continue;
        ComPtr<ID3D11Resource> r;
        ComPtr<ID3D11Texture2D> t;
        v[i]->GetResource(&r);
        D3D11_TEXTURE2D_DESC d{};
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};
        v[i]->GetDesc(&s);
        if (r && SUCCEEDED(r.As(&t))) t->GetDesc(&d);
        at += snprintf(line + at, sizeof(line) - at, " %s%d %ux%u/%u (from mip %u, least %.1f) fmt %d;",
                       i < 6 ? "colour" : "relief", i % 6 + 1, d.Width, d.Height, d.MipLevels,
                       s.Texture2D.MostDetailedMip, t ? ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
                       ? ctx->GetResourceMinLOD(t.Get()) : -1.0f : 0.0f, (int)d.Format);
        v[i]->Release();
        if (at >= (int)sizeof(line) - 60) break;
    }
    VRLOG("ground:%s", line);

    ComPtr<ID3D11Buffer> cb;
    ctx->PSGetConstantBuffers(4, 1, &cb);
    if (!cb || g_cbAge.load() >= 0) return;
    D3D11_BUFFER_DESC d{};
    cb->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Device> dev;
    ctx->GetDevice(&dev);
    g_cb.Reset();
    if (FAILED(dev->CreateBuffer(&d, nullptr, &g_cb))) return;
    ctx->CopyResource(g_cb.Get(), cb.Get());
    g_cbAge.store(0);
}

float ground_volume() { return g_amount.load(); }
void  set_ground_volume(float a) { g_amount.store((std::max)(0.0f, (std::min)(1.0f, a))); }

void ground_volume_tune(const char* what, float v)
{
    if (!strcmp(what, "height")) g_height.store((std::max)(0.0f, (std::min)(0.5f, v)));
    if (!strcmp(what, "far"))    g_far.store((std::max)(2.0f, (std::min)(200.0f, v)));
    if (!strcmp(what, "cavity")) g_cavity.store((std::max)(0.0f, (std::min)(2.0f, v)));
    if (!strcmp(what, "lod"))    g_lod.store((std::max)(-4.0f, (std::min)(4.0f, v)));
    if (!strcmp(what, "grain"))  g_grain.store((std::max)(1e-6f, (std::min)(0.5f, v)));
    if (!strcmp(what, "steps"))  g_steps.store((std::max)(2.0f, (std::min)(64.0f, v)));
}

void ground_volume_start(ID3D11Device* dev)
{
    if (g_volCb || !dev) return;
    const GroundVolumeCb c = volume_now();
    const D3D11_SUBRESOURCE_DATA init{&c, 0, 0};
    const D3D11_BUFFER_DESC d{sizeof(c), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    if (FAILED(dev->CreateBuffer(&d, &init, &g_volCb))) g_volCb = nullptr;
    VRLOG("ground: volume %s", g_volCb ? "ready" : "constant buffer FAILED -- the ground stays flat");
}

void ground_bind(ID3D11DeviceContext* ctx)
{
    if (g_volCb) ctx->PSSetConstantBuffers(13, 1, &g_volCb);
}

void ground_on_present(ID3D11DeviceContext* imm)
{
    if (imm && g_volCb) {
        static GroundVolumeCb s_c;
        static bool s_first = true;
        const GroundVolumeCb c = volume_now();
        if (s_first || memcmp(&c, &s_c, sizeof(c))) {
            s_first = false;
            s_c = c;
            imm->UpdateSubresource(g_volCb, 0, nullptr, &c, 0, 0);
            VRLOG("ground: volume %.0f%%: %.3f m high, to %.0f m, hollows %.2f", g_amount.load() * 100.0f, c.height, c.farEnd, c.cavity);
        }
    }
    const int age = g_cbAge.load();
    if (age < 0) return;
    if (age < 8) { g_cbAge.store(age + 1); return; }
    D3D11_MAPPED_SUBRESOURCE m{};
    if (imm && g_cb && SUCCEEDED(imm->Map(g_cb.Get(), 0, D3D11_MAP_READ, 0, &m))) {
        D3D11_BUFFER_DESC d{};
        g_cb->GetDesc(&d);
        const float* f = static_cast<const float*>(m.pData);
        char line[700];
        int at = 0;
        for (UINT i = 0; i < d.ByteWidth / 16 && i < 11; ++i)
            at += snprintf(line + at, sizeof(line) - at, " [%u] %.4g %.4g %.4g %.4g", i,
                           f[4 * i], f[4 * i + 1], f[4 * i + 2], f[4 * i + 3]);
        if (d.ByteWidth >= 96 && f[16] > 0 && f[17] > 0 && f[18] > 0)
            VRLOG("ground: a block is %.2f x %.2f m; colour 1-3 repeat every %.2f, %.2f, %.2f m", f[6], f[7],
                  f[6] / f[16], f[6] / f[17], f[6] / f[18]);
        VRLOG("ground: constants%s", line);
        imm->Unmap(g_cb.Get(), 0);
    }
    g_cb.Reset();
    g_cbAge.store(-1);
}

} // namespace hooks
