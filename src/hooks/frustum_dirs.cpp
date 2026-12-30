#include "hooks/frustum_dirs.h"
#include "hooks/ground_shader.h"   // dxbc_checksum

#include <algorithm>
#include <cstring>

namespace hooks {
namespace {

uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
void     wr(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

bool has_name(const uint8_t* p, size_t n, const char* s)   // the whole name, its end included
{
    const size_t m = strlen(s) + 1;
    return std::search(p, p + n, s, s + m) != p + n;
}

// Shader model 5's token stream: opcodes, and operands with their swizzles.
constexpr uint32_t kDiv = 14, kDp3 = 16, kMad = 50, kMax = 52, kCustom = 53, kMov = 54, kMul = 56, kRsq = 68;
constexpr uint32_t kDclConstants = 89, kDclTemps = 104;
constexpr uint32_t kToXyz = 0x00100072, kToW = 0x00100082;       // r#.xyz, r#.w to write
constexpr uint32_t kXyz = 0x00100246, kW = 0x00100ff6;           // r#.xyzx, r#.wwww to read
constexpr uint32_t kConst = 0x00208246;                          // cb#[#].xyzx
constexpr uint32_t kNegative = 0x80000000, kMinus = 0x41;
constexpr uint32_t kScalar = 0x4001;
constexpr uint32_t kTypeMask = 0xff000, kTemp = 0, kInput = 0x1000, kOutput = 0x2000, kImmediate = 0x4000;

// CB_GLOBAL_CAMERA, b1: g_vEyePos, g_vViewDir, then g_tmViewProj, a row for each of x, y, z, w.
constexpr uint32_t kCamera = 1, kViewDir = 1, kRowX = 2, kRowY = 3, kRowW = 5, kCameraSize = 6;

struct Code {
    std::vector<uint32_t> t;
    void op(uint32_t o, std::initializer_list<uint32_t> args)
    {
        t.push_back(o | (uint32_t)(args.size() + 1) << 24);
        t.insert(t.end(), args);
    }
};

// The direction in r[dir].xyz, of any length, leaned as the projection is. With rows X, Y
// and W of the matrix, W of length 1: the lean is c = X.W and the scale s = |X - c W|, so
// what an even view calls the direction W + a is really that plus -c (X - c W) / s^2, and
// the same for Y. A matrix that is not there reads as zeroes, and adds none.
void lean(Code& c, uint32_t dir, uint32_t t0, uint32_t t1, uint32_t t2)
{
    constexpr uint32_t kTiny = 0x358637BD;   // 1e-6
    auto part = [&](uint32_t row, uint32_t v, uint32_t s) {   // v.xyz = X - c W, v.w = -c / s^2
        c.op(kDp3, {kToW, v, kConst, kCamera, row, kConst, kCamera, kRowW});
        c.op(kMad, {kToXyz, v, kConst | kNegative, kMinus, kCamera, kRowW, kW, v, kConst, kCamera, row});
        c.op(kDp3, {kToW, s, kXyz, v, kXyz, v});
        c.op(kMax, {kToW, s, kW, s, kScalar, kTiny});
        c.op(kDiv, {kToW, v, kW | kNegative, kMinus, v, kW, s});
    };
    part(kRowX, t0, t2);
    part(kRowY, t1, t2);
    c.op(kMul, {kToXyz, t0, kXyz, t0, kW, t0});
    c.op(kMad, {kToXyz, t0, kXyz, t1, kW, t1, kXyz, t0});
    c.op(kDp3, {kToW, t0, kXyz, dir, kConst, kCamera, kRowW});
    c.op(kMad, {kToXyz, dir, kXyz, t0, kW, t0, kXyz, dir});
}

} // namespace

bool frustum_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out)
{
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    if (!b || len < 64 || len > 32768 || memcmp(b, "DXBC", 4) || rd(b + 24) != len) return false;
    const uint32_t chunks = rd(b + 28);
    if (chunks > 16 || 32 + 4 * (size_t)chunks > len) return false;
    size_t code = 0;
    bool fog = false, low = false, water = false, corners = false;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        if (o + 8 > len || o + 8 + (size_t)rd(b + o + 4) > len) return false;
        const size_t n = rd(b + o + 4);
        if (!memcmp(b + o, "RDEF", 4)) {
            auto has = [&](const char* s) { return has_name(b + o + 8, n, s); };
            corners = has("g_vFrustumDirs");
            low     = corners && has("g_txFogHeight");
            water   = corners && has("g_txTexture0SRGB") && has("g_txZ");
            fog     = has("g_vFogScatterDir") && has("g_txZ");
        }
        if (!memcmp(b + o, "SHEX", 4)) code = o;
    }
    if (!code || !(corners || fog)) return false;
    const uint32_t bytes = rd(b + code + 4), n = rd(b + code + 12), kind = rd(b + code + 8) >> 16;
    if (n < 2 || 4 * (size_t)n > bytes) return false;
    if (kind == 0 ? !(fog || low || water) : kind != 1 || !corners) return false;   // 0 a pixel, 1 a vertex shader
    std::vector<uint32_t> w(n);
    memcpy(w.data(), b + code + 8, 4 * (size_t)n);

    size_t temps = 0, camera = 0, last = 0, at = 0, after = 0;
    uint32_t dir = 0, kindOf = kTemp;
    std::vector<size_t> inputs;    // where the direction is read, when it is an input
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == kCustom ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;
        if (!l || i + l > n) return false;
        const uint32_t* p = &w[i];
        if (op == kDclTemps && l == 2) temps = i + 1;
        if (op == kDclConstants && l == 4) { last = i + l; if (p[2] == kCamera) camera = i + 3; }
        if (kind == 0 && !at && op == kDp3) {
            // fog, water: dp3 r#, direction, g_vViewDir. Low fog: dp3 r#, direction, direction, its length.
            const bool view = l == 8 && p[5] == kConst && p[6] == kCamera && p[7] == kViewDir;
            const bool self = l == 7 && p[3] == kXyz && p[5] == kXyz && p[4] == p[6] && i + l < n && (w[i + l] & 0x7ff) == kRsq;
            if (low ? self : view) {
                kindOf = p[3] & kTypeMask;
                dir = p[4];
                at = i;
                if (fog && !water && kindOf != kInput) return false;    // some material that has fog of its own
                if (kindOf == kInput ? !(fog && !water) : p[3] != kXyz) return false;
            }
        }
        if (at && kindOf == kInput && kind == 0 && op != kCustom)
            for (size_t j = i + 3; j + 1 < i + l; ++j)
                if ((w[j] & 0xfff00003) == 0x00100002 && (w[j] & kTypeMask) == kInput && w[j + 1] == dir) inputs.push_back(j);
        // The vertex shader: mad o1.xyz, v1.xxxx, r#, r#, the last step between the corners.
        if (kind == 1 && op == kMad && l == 9 && p[1] == (kToXyz | kOutput) && p[2] == 1 && (p[3] & kTypeMask) == kInput) {
            if (at) return false;
            at = i;
            after = i + l;
        }
        i += l;
    }
    if (!at || !temps || !last || (kind == 0 && !camera)) return false;
    if (kindOf == kInput && inputs.size() != 2) return false;    // against the view direction, and times the depth

    // Four registers of our own behind the shader's.
    const uint32_t t = w[temps];
    if (t > 4000) return false;
    w[temps] = t + 4;
    if (camera) w[camera] = (std::max)(w[camera], kCameraSize);

    Code c;
    size_t place = at;
    if (kind == 1) {
        const uint32_t to = w[at + 2];
        w[at + 1] = kToXyz;                       // into a register, and from there to the output
        w[at + 2] = t + 3;
        lean(c, t + 3, t, t + 1, t + 2);
        c.op(kMov, {kToXyz | kOutput, to, kXyz, t + 3});
        place = after;
    } else if (kindOf == kInput) {
        c.op(kMov, {kToXyz, t + 3, kXyz | kInput, dir});
        lean(c, t + 3, t, t + 1, t + 2);
        for (size_t j : inputs) { w[j] &= ~kTypeMask; w[j + 1] = t + 3; }
    } else {
        lean(c, dir, t, t + 1, t + 2);
    }
    w.insert(w.begin() + place, c.t.begin(), c.t.end());
    size_t grown = c.t.size();
    if (!camera) {
        const uint32_t dcl[4] = {kDclConstants | 4u << 24, 0x00208e46, kCamera, kCameraSize};
        w.insert(w.begin() + last, dcl, dcl + 4);
        grown += 4;
    }
    w[1] = n + (uint32_t)grown;

    const size_t head = code + 8, tail = head + bytes, more = 4 * grown;
    out.assign(b, b + head);
    out.resize(head + 4 * w.size());
    memcpy(out.data() + head, w.data(), 4 * w.size());
    out.insert(out.end(), b + head + 4 * (size_t)n, b + tail);
    out.insert(out.end(), b + tail, b + len);
    wr(out.data() + 24, (uint32_t)out.size());
    wr(out.data() + code + 4, bytes + (uint32_t)more);
    for (uint32_t i = 0; i < chunks; ++i)
        if (const uint32_t o = rd(b + 32 + 4 * i); o > code) wr(out.data() + 32 + 4 * i, o + (uint32_t)more);
    uint32_t sum[4];
    dxbc_checksum(out.data(), out.size(), sum);
    memcpy(out.data() + 4, sum, 16);
    return true;
}

} // namespace hooks
