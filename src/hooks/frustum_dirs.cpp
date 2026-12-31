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
constexpr uint32_t kDp2 = 15, kAnd = 1, kBreakIf = 3 | 1 << 18, kDiv = 14, kDp3 = 16, kEndLoop = 22, kFtoI = 27, kGe = 29, kIge = 33, kItoF = 43, kLd = 45,
                   kLoop = 48, kLt = 49, kMad = 50, kMax = 52, kCustom = 53, kMov = 54, kMovc = 55, kMul = 56, kResInfo = 61, kRsq = 68;
constexpr uint32_t kDclConstants = 89, kDclPosition = 100, kDclTemps = 104;
constexpr uint32_t kToXyz = 0x00100072, kToW = 0x00100082;       // r#.xyz, r#.w to write
constexpr uint32_t kToX = 0x00100012, kToY = 0x00100022, kToZ = 0x00100042, kToXyzw = 0x001000f2;
constexpr uint32_t kX = 0x00100006, kY = 0x00100556, kZ = 0x00100aa6;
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

// The direction in r[dir].xyz, made anew. Where the pixel is on the screen comes from `at`,
// 0..1 from the top left. With rows X, Y and W of the matrix, W of length 1: the lean is
// c = X.W, the scale s = |X - c W|, and a pixel at x of -1..1 looks along W, plus X - c W
// times (x - c) / s^2, plus the same for Y. The length along W stays what it was.
// No matrix there reads as zeroes, and the direction stays the game's.
struct Place { uint32_t type, reg; bool pixels; };      // pixels: times cb0[0].xy, 1 / the size
// `row`, if there is one, is how the direction changes from a row of pixels to the one above.
constexpr uint32_t kNone = ~0u;
void look(Code& c, uint32_t dir, uint32_t row, Place at, uint32_t t0, uint32_t t1, uint32_t t2, uint32_t t3)
{
    constexpr uint32_t kTiny = 0x358637BD, kHalf = 0x3f000000, kOne = 0x3f800000, kTwo = 0x40000000, kMinusOne = 0xbf800000, kMinusTwo = 0xc0000000;
    constexpr uint32_t kConstX = 0x00208006, kConstY = 0x00208556;
    c.op(kMov, {kToX, t2, (kX & ~kTypeMask) | at.type, at.reg});
    c.op(kMov, {kToY, t2, (kY & ~kTypeMask) | at.type, at.reg});
    if (at.pixels) {
        c.op(kMul, {kToX, t2, kX, t2, kConstX, 0, 0});
        c.op(kMul, {kToY, t2, kY, t2, kConstY, 0, 0});
    }
    c.op(kMad, {kToX, t2, kX, t2, kScalar, kTwo, kScalar, kMinusOne});
    c.op(kMad, {kToY, t2, kY, t2, kScalar, kMinusTwo, kScalar, kOne});
    auto part = [&](uint32_t line, uint32_t v, uint32_t place) {  // v.xyz = X - c W, v.w = (x - c) / s^2
        c.op(kDp3, {kToW, v, kConst, kCamera, line, kConst, kCamera, kRowW});
        c.op(kMad, {kToXyz, v, kConst | kNegative, kMinus, kCamera, kRowW, kW, v, kConst, kCamera, line});
        c.op(kDp3, {kToW, t2, kXyz, v, kXyz, v});
        c.op(kMax, {kToW, t2, kW, t2, kScalar, kTiny});
        c.op(kMad, {kToW, v, kW | kNegative, kMinus, v, kScalar, kOne, place, t2});
        c.op(kDiv, {kToW, v, kW, v, kW, t2});
    };
    part(kRowX, t0, kX);
    part(kRowY, t1, kY);
    c.op(kDp3, {kToZ, t2, kConst, kCamera, kRowW, kConst, kCamera, kRowW});
    c.op(kLt, {kToZ, t2, kScalar, kHalf, kZ, t2});
    if (row != kNone) {
        c.op(kDp3, {kToX, t2, kXyz, dir, kConst, kCamera, kRowW});
        c.op(kDiv, {kToW, t2, kX, t2, kW, t2});
        c.op(kMul, {kToW, t2, kW, t2, kScalar, kTwo});
        c.op(kMul, {kToW, t2, kW, t2, kConstY, 0, 0});
        c.op(kMul, {kToXyz, t3, kXyz, t1, kW, t2});
        c.op(kMovc, {kToXyz, row, kZ, t2, kXyz, t3, kXyz, row});
    }
    c.op(kMul, {kToXyz, t1, kXyz, t1, kW, t1});
    c.op(kMad, {kToXyz, t0, kXyz, t0, kW, t0, kXyz, t1});
    c.op(kMad, {kToXyz, t0, kXyz, t0, kScalar, kOne, kConst, kCamera, kRowW});
    c.op(kDp3, {kToW, t0, kXyz, dir, kConst, kCamera, kRowW});
    c.op(kMul, {kToXyz, t0, kXyz, t0, kW, t0});
    c.op(kMovc, {kToXyz, dir, kZ, t2, kXyz, t0, kXyz, dir});
}

// How far along r[dir] the scene is, into r[to].w: its depth, over the part of a step that
// goes into the picture. Not there, or nothing drawn: very far. Leaves r[to].xyz spoilt.
constexpr uint32_t kDepth = 80, kTexture2d = 0x800000c2, kFloats = 0x00155543;
void reach(Code& c, uint32_t dir, Place at, uint32_t to, uint32_t t0, uint32_t t1)
{
    constexpr uint32_t kFar = 0x49742400, kTiny = 0x3a83126f;    // 1e6, 0.001
    c.op(kResInfo | 1u << 31, {kTexture2d, kFloats, kToXyzw, t0, kScalar, 0, 0x00107e46, kDepth});
    c.op(kMul, {kToX, t0, kX, t0, (kX & ~kTypeMask) | at.type, at.reg});
    c.op(kMul, {kToY, t0, kY, t0, (kY & ~kTypeMask) | at.type, at.reg});
    c.op(kFtoI, {kToX, t0, kX, t0});
    c.op(kFtoI, {kToY, t0, kY, t0});
    c.op(kMov, {kToZ, t0, kScalar, 0});
    c.op(kMov, {kToW, t0, kScalar, 0});
    c.op(kLd | 1u << 31, {kTexture2d, kFloats, kToXyzw, t0, 0x00100e46, t0, 0x00107e46, kDepth});
    c.op(kDp3, {kToX, t1, kXyz, dir, kXyz, dir});
    c.op(kRsq, {kToX, t1, kX, t1});
    c.op(kDp3, {kToY, t1, kXyz, dir, kConst, kCamera, kRowW});
    c.op(kMul, {kToX, t1, kX, t1, kY, t1});
    c.op(kMax, {kToX, t1, kX, t1, kScalar, kTiny});
    c.op(kDiv, {kToY, t1, kX, t0, kX, t1});
    c.op(kLt, {kToZ, t1, kScalar, kTiny, kX, t0});
    c.op(kMovc, {kToW, to, kZ, t1, kY, t1, kScalar, kFar});
}

} // namespace

bool fog_overlay(const void* bytecode, size_t len)
{
    const uint8_t* b = static_cast<const uint8_t*>(bytecode);
    return b && len >= 64 && len <= 8192 && has_name(b, len, "g_txFogColor") && has_name(b, len, "g_txFogMask");
}

bool frustum_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out, bool* lowFog)
{
    if (lowFog) *lowFog = false;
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
    uint32_t position = kNone;     // the input that holds the pixel's own place
    uint32_t row = kNone;          // the water's step from row to row: mul r#.xyz, r#, 1 / height
    bool target = false;           // CB_GLOBAL_TARGET, b0: 1 / the size of the picture
    // The low fog's walk along the ray: for (i = 0; i < 128; ++i) { t = i * step + start; ... }
    size_t walk = 0, step = 0, done = 0, flat = 0;
    uint32_t count = 0, countAt = 0, steps = 0, way = 0;
    for (size_t i = 2; i < n;) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == kCustom ? (i + 1 < n ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;
        if (!l || i + l > n) return false;
        const uint32_t* p = &w[i];
        if (op == kDclTemps && l == 2) temps = i + 1;
        if (op == kDclConstants && l == 4) { last = i + l; if (p[2] == kCamera) camera = i + 3; if (p[2] == 0) target = true; }
        if (op == kDclPosition && l == 4 && p[3] == 1) position = p[2];
        if (water && !at && op == kMul && l == 8 && p[1] == kToXyz && p[3] == kXyz && p[2] == p[4] && p[5] == 0x00208556 && !p[6] && !p[7]) row = p[2];
        if (low && at && op == kLoop && !walk && i + 1 + 5 + 3 + 5 < n) {
            const uint32_t* q = p + 1;     // ige r#, r[count], l(steps); breakc_nz; itof; mad r[way].w, ..., start
            if ((q[0] & 0x7ff) == kIge && q[0] >> 24 == 7 && q[3] == 0x0010000a + ((q[3] >> 4 & 3) << 4) && q[5] == kScalar &&
                (q[7] & 0x7ff) == 3 && q[7] >> 24 == 3 && (q[10] & 0x7ff) == kItoF && q[10] >> 24 == 5 &&
                (q[15] & 0x7ff) == kMad && q[16] == kToW) {
                walk = i; count = q[4]; steps = q[6]; way = q[17];
                countAt = q[3];
                step = i + 1 + 15 + (q[15] >> 24 & 0x7f);
            }
        }
        // The wisps go by the way along the ground, but it is given the whole length of the ray:
        // dp2 r#.y, dir.xz, dir.xz; rsq. Seen from above they would slide over the ground.
        if (low && at && !walk && op == kDp2 && l == 7 && p[4] == dir && p[6] == dir && p[3] == p[5]) flat = i;
        if (walk && !done && op == kEndLoop) done = i + l;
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

    if (water && row == kNone) return false;
    if (low && (!walk || !done || !flat || step >= done || !steps)) return false;
    if ((fog || water) && (!target || position == kNone)) return false;
    // After the walk: mov o0.xyz, r[colour]; mov o1.xyzw, r[mask].wwww
    if (low && !(done + 10 < n && w[done] == (kMov | 5u << 24) && w[done + 1] == (kToXyz | kOutput) && w[done + 2] == 0 && w[done + 3] == kXyz &&
                 w[done + 5] == (kMov | 5u << 24) && w[done + 6] == (kToXyzw | kOutput) && w[done + 7] == 1 && w[done + 8] == kW)) return false;

    // Four registers of our own behind the shader's.
    const uint32_t t = w[temps];
    if (t > 4000) return false;
    w[temps] = t + 4;
    if (camera) w[camera] = (std::max)(w[camera], kCameraSize);

    if (low) { w[flat] = kDp3 | 7u << 24; w[flat + 3] = w[flat + 5] = kXyz; }
    Code c, stop, even;
    size_t place = at;
    // The place on the screen: the corners' own 0..1 where the shader has it, or the pixel's.
    const Place spot = kind == 1 ? Place{kInput, 1, false} : low ? Place{kInput, 0, false} : Place{kInput, position, true};
    if (kind == 1) {
        const uint32_t to = w[at + 2];
        w[at + 1] = kToXyz;                       // into a register, and from there to the output
        w[at + 2] = t + 3;
        look(c, t + 3, kNone, spot, t, t + 1, t + 2, kNone);
        c.op(kMov, {kToXyz | kOutput, to, kXyz, t + 3});
        place = after;
    } else if (kindOf == kInput) {
        c.op(kMov, {kToXyz, t + 3, kXyz | kInput, dir});
        look(c, t + 3, kNone, spot, t, t + 1, t + 2, kNone);
        for (size_t j : inputs) { w[j] &= ~kTypeMask; w[j + 1] = t + 3; }
    } else {
        look(c, dir, row, spot, t, t + 1, t + 2, t + 3);
    }
    if (low) {
        // Stop at what the pixel shows, one step at the least, and take the fog that far for
        // the whole walk's: the pass that lays it over the scene scales it by the distance.
        reach(c, dir, spot, t + 3, t, t + 1);
        constexpr uint32_t kReadX = 0x0010000a, kReadY = 0x0010001a, kReadW = 0x0010003a;
        stop.op(kGe, {kToX, t, kReadW, way, kReadW, t + 3});
        stop.op(kIge, {kToY, t, countAt, count, kScalar, 1});
        stop.op(kAnd, {kToX, t, kReadX, t, kReadY, t});
        stop.op(kBreakIf, {kReadX, t});
        const uint32_t colour = w[done + 4], mask = w[done + 9];
        even.op(kItoF, {kToX, t, countAt, count});
        const float all = (float)steps;
        uint32_t bits;
        memcpy(&bits, &all, 4);
        even.op(kDiv, {kToX, t, kScalar, bits, kReadX, t});
        even.op(kMul, {kToXyz, colour, kXyz, colour, kX, t});
        even.op(kMul, {kToW, mask, kW, mask, kX, t});
    }
    // From the last place to the first, so that each is still where it was found.
    size_t grown = 0;
    auto put = [&](size_t where, const std::vector<uint32_t>& what) {
        w.insert(w.begin() + where, what.begin(), what.end());
        grown += what.size();
    };
    if (low) { put(done, even.t); put(step, stop.t); }
    put(place, c.t);
    if (low) put(last, {88 | 3 << 11 | 4u << 24, 0x00107000, kDepth, 0x00005555});
    if (!camera) put(last, {kDclConstants | 4u << 24, 0x00208e46, kCamera, kCameraSize});
    w[1] = n + (uint32_t)grown;
    if (lowFog) *lowFog = low;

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
