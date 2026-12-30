#include "hooks/lens_effects.h"
#include "hooks/ground_shader.h"   // dxbc_checksum

#include <algorithm>
#include <cstring>

namespace hooks {
namespace {

uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

bool has_name(const uint8_t* p, size_t n, const char* s)   // the whole name, its end included
{
    const size_t m = strlen(s) + 1;
    return std::search(p, p + n, s, s + m) != p + n;
}

// Opcodes, operand types and literals of shader model 5's token stream.
constexpr uint32_t kAdd = 0, kMad = 50, kMin = 51, kCustom = 53, kMov = 54, kMul = 56, kNop = 58, kSample = 69;
constexpr uint32_t kTemp = 0, kOutput = 2, kResource = 7, kConstants = 8;
constexpr uint32_t kScalar = 0x4001, kVector = 0x4002, kOne = 0x3F800000;
constexpr uint32_t kVignette = 0x4019999A;     // 2.4
constexpr uint32_t kHalfMax = 0x477C0000;      // 64512
uint32_t type(uint32_t operand) { return operand >> 12 & 0xff; }

// The last pass's textures: t1 the film grain, t2 the mirrored bright parts, t3 the dirt,
// t6 the glow of the sky, t9 the haze.
constexpr uint32_t kLast = 1u << 1 | 1u << 2 | 1u << 3 | 1u << 6 | 1u << 9;
constexpr uint32_t kLastAlways = 1u << 3 | 1u << 9;   // the others are in some of the 256

// The instruction at `w`, `l` tokens long and with its result at `dest`, becomes
// mov result, l(0, 0, 0, 0), and nops for the rest of its room.
bool blank(uint32_t* w, size_t l, size_t dest)
{
    if (l < 8) return false;
    const uint32_t mov[8] = {kMov | 8u << 24, w[dest], w[dest + 1], kVector, 0, 0, 0, 0};
    memcpy(w, mov, sizeof(mov));
    for (size_t k = 8; k < l; ++k) w[k] = kNop | 1u << 24;
    return true;
}

} // namespace

LensPart lens_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out)
{
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    if (!b || len < 64 || len > 32768 || memcmp(b, "DXBC", 4) || rd(b + 24) != len) return LensPart::None;
    const uint32_t chunks = rd(b + 28);
    if (chunks > 16 || 32 + 4 * (size_t)chunks > len) return LensPart::None;
    size_t code = 0;
    LensPart part = LensPart::None;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        if (o + 8 > len || o + 8 + (size_t)rd(b + o + 4) > len) return LensPart::None;
        const size_t n = rd(b + o + 4);
        if (!memcmp(b + o, "RDEF", 4)) {
            auto has = [&](const char* s) { return has_name(b + o + 8, n, s); };
            if (has("g_txCameraBokeh") && has("g_txVigneteFlare")) part = LensPart::LastPass;
            else if (has("PS_HDR_TEX2_TEX[0]") && has("PS_REG_HDR_TONEMAP_PARAMS")) part = LensPart::Bloom;
            else if (has("PS_LIGHTSHAFTS_DEPTH_TEX[0]") && has("PS_REG_LIGHTSHAFTS_PARAMS3")) part = LensPart::SunShafts;
            else if (has("g_txBlurred") && has("g_fExplicitBlur")) part = LensPart::DepthBlur;
        }
        if (!memcmp(b + o, "SHEX", 4) || !memcmp(b + o, "SHDR", 4)) code = o;
    }
    if (part == LensPart::None || !code) return LensPart::None;

    const uint32_t bytes = rd(b + code + 4), n = rd(b + code + 12);   // n: tokens, version and length included
    if (n < 2 || 4 * (size_t)n > bytes || (rd(b + code + 8) >> 16) != 0) return LensPart::None;   // 0: a pixel shader
    std::vector<uint32_t> w(n);
    memcpy(w.data(), b + code + 8, 4 * (size_t)n);

    // sample_indexable r#.mask, v#, t#, s#: 3 tokens of opcode, then 2 for each operand.
    constexpr size_t kSampleLen = 11, kSampleDest = 3, kSampleTex = 7;
    uint32_t seen = 0;
    int done = 0;
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == kCustom ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;
        if (!l || i + l > n) return LensPart::None;
        uint32_t* const p = &w[i];
        const uint32_t tex = op == kSample && l == kSampleLen && type(p[kSampleDest]) == kTemp && type(p[kSampleTex]) == kResource
                           ? p[kSampleTex + 1] : ~0u;
        switch (part) {
        case LensPart::LastPass:
            if (tex < 32 && (kLast >> tex & 1)) {
                if (seen >> tex & 1) return LensPart::None;   // each is read once
                seen |= 1u << tex;
                blank(p, l, kSampleDest);
            }
            // The vignette, 1 - 2.4 * strength * r^3: mad r#, -r#, l(2.4), l(1.0).
            else if (op == kMad && l >= 5 && p[l - 4] == kScalar && p[l - 3] == kVignette && p[l - 2] == kScalar && p[l - 1] == kOne)
                p[l - 3] = 0;
            break;
        case LensPart::Bloom:
            // Tone mapping: colour = scene (t0) + bloom (t1), each held under 64512 first.
            // The other passes of the kind that read a t1 do not do that to it.
            if (tex == 1 && i + l < n && (w[i + l] & 0x7ff) == kMin
                && std::find(p + l, w.data() + std::min<size_t>(n, i + l + 12), kHalfMax) != w.data() + std::min<size_t>(n, i + l + 12)) {
                blank(p, l, kSampleDest);
                ++done;
            }
            break;
        case LensPart::SunShafts:
            // What the rays are drawn from: mul o0.xyz, ..., cb4[2], the last word on it.
            if (op == kMul && type(p[1]) == kOutput && type(p[l - 3]) == kConstants && p[l - 1] == 2)
                done += blank(p, l, 1);
            break;
        case LensPart::DepthBlur:
            // The blurred picture, laid over the sharp one by alpha: add_sat o0.w, mask, cb4[0].x
            if (op == kAdd && type(p[1]) == kOutput && type(p[l - 3]) == kConstants)
                done += blank(p, l, 1);
            break;
        default: break;
        }
        i += l;
    }
    if (part == LensPart::LastPass ? (seen & kLastAlways) != kLastAlways : done != 1) return LensPart::None;   // not the pass this knows

    out.assign(b, b + len);
    memcpy(out.data() + code + 8, w.data(), 4 * (size_t)n);
    uint32_t sum[4];
    dxbc_checksum(out.data(), out.size(), sum);
    memcpy(out.data() + 4, sum, 16);
    return part;
}

} // namespace hooks
