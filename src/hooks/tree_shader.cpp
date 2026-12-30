#include "hooks/tree_shader.h"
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

constexpr uint32_t kAlbedo = 95, kNoise = 82, kDither = 83;

} // namespace

bool tree_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out)
{
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    // The real ones are 4 - 10 KB; most of what comes by is not, and goes no further.
    if (!b || len < 64 || len > 16384 || memcmp(b, "DXBC", 4) || rd(b + 24) != len) return false;
    const uint32_t chunks = rd(b + 28);
    if (chunks > 16 || 32 + 4 * (size_t)chunks > len) return false;
    size_t code = 0;
    bool names = false;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        if (o + 8 > len || o + 8 + (size_t)rd(b + o + 4) > len) return false;
        const size_t n = rd(b + o + 4);
        if (!memcmp(b + o, "RDEF", 4)) names = has_name(b + o + 8, n, "g_txAlbedo") && has_name(b + o + 8, n, "g_txBlueNoise");
        if (!memcmp(b + o, "SHEX", 4) || !memcmp(b + o, "SHDR", 4)) code = o;
    }
    if (!names || !code) return false;

    const uint32_t bytes = rd(b + code + 4), n = rd(b + code + 12);   // n: tokens, version and length included
    if (n < 2 || 4 * (size_t)n > bytes || (rd(b + code + 8) >> 16) != 0) return false;   // 0: a pixel shader
    std::vector<uint32_t> w(n);
    memcpy(w.data(), b + code + 8, 4 * (size_t)n);

    size_t dcl = 0, cut = 0;
    bool discards = false;
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == 53 ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;   // 53: custom data
        if (!l || i + l > n) return false;
        if (op >= 101 && op <= 103) return false;                       // dcl_output: it draws something
        if (op == 13) discards = true;
        if (op == 90 && l == 3) {                                       // dcl_sampler
            if (w[i + 2] == kLeafShared) dcl = i + 2;
            if (w[i + 2] == kLeafCut) return false;
        }
        if (op == 88 && l == 4 && w[i + 2] != kAlbedo && w[i + 2] != kNoise && w[i + 2] != kDither) return false;   // dcl_resource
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
            if (tex == kAlbedo) {
                if (op != 69 || cut || !sampler || w[sampler] != kLeafShared) return false;
                // Compared with the game's threshold (cb5[2]) at once: a cut-out. Two shaders
                // read the same alpha only to dissolve what touches the camera; not those.
                const size_t m = i + l, ml = m < n ? (w[m] >> 24) & 0x7f : 0;
                if (ml < 4 || m + ml > n || (w[m] & 0x7ff) != 0 || w[m + ml - 2] != 5 || w[m + ml - 1] != 2) return false;
                cut = sampler;
            } else if (sampler && w[sampler] == kLeafShared) {
                return false;
            }
        }
        i += l;
    }
    if (!dcl || !cut || !discards) return false;

    w[dcl] = w[cut] = kLeafCut;
    out.assign(b, b + len);
    memcpy(out.data() + code + 8, w.data(), 4 * (size_t)n);
    uint32_t sum[4];
    dxbc_checksum(out.data(), out.size(), sum);
    memcpy(out.data() + 4, sum, 16);
    return true;
}

} // namespace hooks
