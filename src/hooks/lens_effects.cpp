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

constexpr uint32_t kDirt = 3, kHaze = 9;   // g_txCameraBokeh, g_txVigneteFlare: t3 and t9 in all 256
constexpr uint32_t kScalar = 0x4001, kVignette = 0x4019999A, kOne = 0x3F800000;   // l(2.4), l(1.0)

} // namespace

bool lens_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out)
{
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    if (!b || len < 64 || len > 32768 || memcmp(b, "DXBC", 4) || rd(b + 24) != len) return false;
    const uint32_t chunks = rd(b + 28);
    if (chunks > 16 || 32 + 4 * (size_t)chunks > len) return false;
    size_t code = 0;
    bool names = false;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        if (o + 8 > len || o + 8 + (size_t)rd(b + o + 4) > len) return false;
        const size_t n = rd(b + o + 4);
        if (!memcmp(b + o, "RDEF", 4)) names = has_name(b + o + 8, n, "g_txCameraBokeh") && has_name(b + o + 8, n, "g_txVigneteFlare");
        if (!memcmp(b + o, "SHEX", 4) || !memcmp(b + o, "SHDR", 4)) code = o;
    }
    if (!names || !code) return false;

    const uint32_t bytes = rd(b + code + 4), n = rd(b + code + 12);   // n: tokens, version and length included
    if (n < 2 || 4 * (size_t)n > bytes || (rd(b + code + 8) >> 16) != 0) return false;   // 0: a pixel shader
    std::vector<uint32_t> w(n);
    memcpy(w.data(), b + code + 8, 4 * (size_t)n);

    // sample_indexable r#.mask, v#, t#, s#: 3 tokens of opcode, then 2 for each operand.
    constexpr uint32_t kMad = 50, kCustom = 53, kMov = 54, kNop = 58, kSample = 69;
    constexpr size_t kLen = 11, kDest = 3, kTex = 7;
    int dirt = 0, haze = 0;
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == kCustom ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;
        if (!l || i + l > n) return false;
        if (op == kSample && l == kLen && (w[i + kDest] >> 12 & 0xff) == 0 && (w[i + kTex] >> 12 & 0xff) == 7
            && (w[i + kTex + 1] == kDirt || w[i + kTex + 1] == kHaze)) {
            ++(w[i + kTex + 1] == kDirt ? dirt : haze);
            // mov r#.mask, l(0, 0, 0, 0), and nops for the rest of its room.
            const uint32_t mov[8] = {kMov | 8u << 24, w[i + kDest], w[i + kDest + 1], 0x4002, 0, 0, 0, 0};
            memcpy(&w[i], mov, sizeof(mov));
            for (size_t k = 8; k < kLen; ++k) w[i + k] = kNop | 1u << 24;
        }
        // The vignette, 1 - 2.4 * strength * r^3: mad r#, -r#, l(2.4), l(1.0).
        if (op == kMad && l >= 5 && w[i + l - 4] == kScalar && w[i + l - 3] == kVignette && w[i + l - 2] == kScalar && w[i + l - 1] == kOne)
            w[i + l - 3] = 0;
        i += l;
    }
    if (dirt != 1 || haze != 1) return false;   // not the pass this knows

    out.assign(b, b + len);
    memcpy(out.data() + code + 8, w.data(), 4 * (size_t)n);
    uint32_t sum[4];
    dxbc_checksum(out.data(), out.size(), sum);
    memcpy(out.data() + 4, sum, 16);
    return true;
}

} // namespace hooks
