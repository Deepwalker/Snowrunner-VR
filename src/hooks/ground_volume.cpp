#include "hooks/ground_volume.h"
#include "hooks/ground_shader.h"
#include <cstring>

namespace hooks {
namespace {

using W = std::vector<uint32_t>;
uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
uint32_t fbits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }

// --- a very small assembler: operands as the runs of tokens they are ---------
enum { X = 1, Y = 2, Z = 4, XY = 3, ZW = 12, XYZ = 7, XYZW = 15, WW = 8 };
constexpr uint32_t sw(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a | b << 2 | c << 4 | d << 6; }
constexpr uint32_t kXYZW = sw(0, 1, 2, 3);
constexpr uint32_t all(uint32_t c) { return sw(c, c, c, c); }

W dst(uint32_t r, uint32_t mask) { return {2u | mask << 4 | 1u << 20, r}; }
W reg(uint32_t type, uint32_t r, uint32_t s) { return {2u | 1u << 2 | s << 4 | type << 12 | 1u << 20, r}; }
W tmp(uint32_t r, uint32_t s) { return reg(0, r, s); }
W in(uint32_t r, uint32_t s) { return reg(1, r, s); }
W cb(uint32_t slot, uint32_t i, uint32_t s) { return {2u | 1u << 2 | s << 4 | 8u << 12 | 2u << 20, slot, i}; }
W one(uint32_t r, uint32_t c) { return {2u | 2u << 2 | c << 4 | 1u << 20, r}; }     // a single component
W num(float f) { return {2u | 4u << 12, fbits(f), fbits(f), fbits(f), fbits(f)}; }
W num(float a, float b, float c, float d) { return {2u | 4u << 12, fbits(a), fbits(b), fbits(c), fbits(d)}; }
W tex(uint32_t t) { return {2u | 1u << 2 | kXYZW << 4 | 7u << 12 | 1u << 20, t}; }
W smp(uint32_t s) { return {6u << 12 | 1u << 20, s}; }
W neg(W a) { a[0] |= 1u << 31; a.insert(a.begin() + 1, 0x41); return a; }
W mag(W a) { a[0] |= 1u << 31; a.insert(a.begin() + 1, 0x81); return a; }

enum : uint32_t { ADD = 0, BREAKC = 3, DIV = 14, DP3 = 16, ENDIF = 21, ENDLOOP = 22, IF = 31, LOG = 47,
                  LOOP = 48, LT = 49, MAD = 50, MIN = 51, MAX = 52, MOV = 54, MUL = 56, RSQ = 68, SAMPLE_L = 72,
                  SAMPLE_D = 73, SQRT = 75, RTX = 122, RTY = 124 };
constexpr uint32_t SAT = 1u << 13, NZ = 1u << 18;

struct Emit {
    W& w;
    W  ext;     // what follows a texture read's opcode: the dimension and return type
    void op(uint32_t code, std::initializer_list<W> args, bool sampled = false)
    {
        const size_t at = w.size();
        w.push_back(code);
        if (sampled && !ext.empty()) { w[at] |= 1u << 31; w.insert(w.end(), ext.begin(), ext.end()); }
        for (const W& a : args) w.insert(w.end(), a.begin(), a.end());
        w[at] |= (uint32_t)(w.size() - at) << 24;
    }
};

struct Range { uint32_t op; size_t at, len; };
bool walk(const W& w, std::vector<Range>& out)
{
    for (size_t i = 2; i < w.size();) {
        const uint32_t op = w[i] & 0x7ff;
        const size_t l = op == 53 ? (i + 1 < w.size() ? w[i + 1] : 0) : (w[i] >> 24) & 0x7f;
        if (!l || i + l > w.size()) return false;
        out.push_back({op, i, l});
        i += l;
    }
    return true;
}

} // namespace

GroundLayout ground_layout(const uint8_t* b, size_t len)
{
    GroundLayout g;
    const uint32_t chunks = rd(b + 28);
    bool block = false, tilings = false, blocks = false, mudTiling = false, eye = false;
    int pos = -1, nor = -1, muv = -1, mud = -1;
    uint32_t mudMask = 0;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t o = rd(b + 32 + 4 * i);
        const uint8_t* c = b + o + 8;
        const size_t n = rd(b + o + 4);
        const auto name = [&](uint32_t at) { return at < n ? reinterpret_cast<const char*>(c + at) : ""; };
        if (!memcmp(b + o, "RDEF", 4) && n >= 16) {
            const uint32_t cbs = rd(c), cbo = rd(c + 4), rs = rd(c + 8), rso = rd(c + 12);
            if (cbo + (size_t)cbs * 24 > n || rso + (size_t)rs * 32 > n) return g;
            for (uint32_t k = 0; k < cbs; ++k) {
                const uint8_t* q = c + cbo + 24 * k;
                const uint32_t vars = rd(q + 4), vo = rd(q + 8);
                int slot = -1;
                for (uint32_t r = 0; r < rs; ++r) {
                    const uint8_t* e = c + rso + 32 * r;
                    if (rd(e + 4) == 0 && !strcmp(name(rd(e)), name(rd(q)))) slot = (int)rd(e + 20);
                }
                if (vo + (size_t)vars * 40 > n) return g;
                for (uint32_t v = 0; v < vars; ++v) {
                    const uint8_t* e = c + vo + 40 * v;
                    const char* s = name(rd(e));
                    const uint32_t at = rd(e + 4);
                    if (slot == 4 && at == 16 && !strcmp(s, "g_vBlockPosData")) block = true;
                    if (slot == 4 && at == 64 && !strcmp(s, "g_vTerrainLayersUvTilings")) tilings = true;
                    if (slot == 4 && at == 88 && !strcmp(s, "g_vTerrainBlocksNum")) blocks = true;
                    if (slot == 4 && at == 160 && !strcmp(s, "g_vTerrainMudUvTiling")) mudTiling = true;
                    if (slot == 1 && at == 0 && !strcmp(s, "g_vEyePos")) eye = true;
                }
            }
        }
        if (!memcmp(b + o, "ISGN", 4) && n >= 8) {
            const uint32_t k = rd(c);
            if (8 + (size_t)k * 24 > n) return g;
            for (uint32_t e = 0; e < k; ++e) {
                const uint8_t* q = c + 8 + 24 * e;
                const uint32_t idx = rd(q + 4), used = (rd(q + 20) >> 8) & 15;
                const int r = (int)rd(q + 16);
                const char* s = name(rd(q));
                if (!strcmp(s, "TEXCOORD") && idx == 0 && (used & 7) == 7) pos = r;
                if (!strcmp(s, "TEXCOORD") && idx == 1 && (used & 7) == 7) nor = r;
                if (!strcmp(s, "TEXCOORD") && idx == 2 && (used & 12) == 12) muv = r;
                if (!strcmp(s, "COLOR") && idx == 2) { mud = r; mudMask = used; }
            }
        }
    }
    if (!block || !tilings || !blocks || !eye || pos < 0 || nor < 0) return g;
    g.terrain = true;
    g.position = (uint32_t)pos;
    g.normal = (uint32_t)nor;
    if (mudTiling && muv >= 0 && mud >= 0 && (mudMask & 5) == 5) { g.mud = mud; g.mudUv = (uint32_t)muv; }
    return g;
}

bool ground_add_volume(std::vector<uint32_t>& w, const GroundLayout& lay)
{
    std::vector<Range> ins;
    if (!lay.terrain || !walk(w, ins)) return false;

    // What is there to work with.
    size_t firstRead = 0, afterCb = 0, temps = 0;
    bool layer[6] = {}, weights = false, b1 = false, b4 = false, b13 = false;
    int depth = 0;
    for (const Range& r : ins) {
        const uint32_t* t = &w[r.at];
        if (r.op == 104) temps = r.at + 1;
        if (r.op == 89) {
            afterCb = r.at + r.len;
            b1 |= t[2] == 1;
            b4 |= t[2] == 4 && t[3] >= 6;
            b13 |= t[2] == 13;
        }
        if (r.op == IF || r.op == LOOP || r.op == 76) ++depth;
        if (r.op == ENDIF || r.op == ENDLOOP || r.op == 23) --depth;
        if (r.op == 88 && t[2] == 42) weights = true;                    // dcl_resource
        if (r.op == 69) {
            // sample dst(2) uv(2) t(2) s(2): the terrain's own reads are all of this shape
            const uint32_t s = t[r.len - 1], x = t[r.len - 3];
            if (s != kGroundColour && s != kGroundRelief) continue;
            if (x < 30 || x > 41 || depth) return false;
            uint32_t e = 1;
            while (t[e - 1] >> 31) ++e;
            if (r.len != e + 8 || (t[e] >> 31) || (t[e + 2] >> 31) || ((t[e + 2] >> 12) & 0xff) != 0) return false;
            if (!firstRead) firstRead = r.at;
            if (x < 36) layer[x - 30] = true;
        }
    }
    if (!firstRead || !afterCb || !temps || !weights || !b1 || !b4 || b13 || !layer[0]) return false;
    const bool mud = lay.mud >= 0 && layer[4] && layer[5];
    if (layer[4] != layer[5] || (layer[4] && !mud)) return false;

    const uint32_t n = w[temps];
    const uint32_t G = n, SH = n + 1, K = n + 2, MK = n + 3, B = n + 4, S = n + 5, T = n + 6, L = n + 7,
                   ML = n + 8, M = n + 9, U = n + 10, V = n + 11, D = n + 12, count = 13;
    const uint32_t P = lay.position, N = lay.normal;

    W out(w.begin(), w.begin() + 2);
    Emit e{out, {}};
    const auto preamble = [&] {
        e.op(RTX, {dst(G, XY), in(P, sw(0, 2, 0, 0))});
        e.op(RTY, {dst(G, ZW), in(P, sw(0, 0, 0, 2))});
        e.op(MOV, {dst(SH, XYZW), num(0, 0, 1, 0)});
        e.op(DIV, {dst(B, ZW), num(1), cb(4, 1, kXYZW)});
        e.op(MUL, {dst(K, XYZW), cb(4, 4, kXYZW), tmp(B, all(2))});                  // repeats per metre
        if (mud) e.op(MUL, {dst(MK, XY), cb(4, 10, sw(0, 1, 0, 0)), num(0.144f)});
        e.op(ADD, {dst(S, XYZ), cb(1, 0, kXYZW), neg(in(P, kXYZW))});
        e.op(DP3, {dst(S, WW), tmp(S, kXYZW), tmp(S, kXYZW)});
        e.op(SQRT, {dst(S, WW), tmp(S, all(3))});
        e.op(ADD, {dst(T, WW), cb(13, 0, all(2)), neg(tmp(S, all(3)))});
        e.op(MUL | SAT, {dst(T, WW), tmp(T, all(3)), cb(13, 0, all(3))});            // nearness
        e.op(MUL, {dst(D, Y), tmp(T, all(3)), cb(13, 1, all(0))});                   // hollows, here
        e.op(MUL, {dst(T, WW), tmp(T, all(3)), cb(13, 0, all(0))});                  // height, here
        e.op(LT, {dst(D, X), num(0), tmp(T, all(3))});
        e.op(IF | NZ, {one(D, 0)});
        e.op(DIV, {dst(S, XYZ), tmp(S, kXYZW), tmp(S, all(3))});
        e.op(DP3, {dst(M, X), in(N, kXYZW), in(N, kXYZW)});
        e.op(RSQ, {dst(M, X), tmp(M, all(0))});
        e.op(MUL, {dst(U, XYZ), in(N, kXYZW), tmp(M, all(0))});
        e.op(DP3, {dst(M, Y), tmp(U, kXYZW), tmp(S, kXYZW)});
        e.op(MAX, {dst(M, Y), tmp(M, all(1)), cb(13, 1, all(3))});
        e.op(DIV, {dst(M, Y), tmp(U, all(1)), tmp(M, all(1))});
        e.op(MUL, {dst(M, Y), tmp(M, all(1)), tmp(T, all(3))});
        e.op(MUL, {dst(S, XY), tmp(S, sw(0, 2, 0, 0)), tmp(M, all(1))});             // metres across for the whole height
        e.op(MUL, {dst(U, XY), cb(4, 1, sw(2, 3, 2, 2)), cb(4, 5, sw(2, 3, 2, 2))});
        e.op(DIV, {dst(U, XY), in(P, sw(0, 2, 0, 0)), tmp(U, sw(0, 1, 0, 0))});
        e.op(ADD, {dst(U, XY), tmp(U, sw(0, 1, 0, 0)), num(0.5f)});
        e.op(SAMPLE_L, {dst(T, XYZ), tmp(U, sw(0, 1, 0, 0)), tex(42), smp(2), num(0)}, true);
        e.op(MUL, {dst(B, XY), tmp(U, sw(0, 1, 0, 0)), cb(4, 5, sw(2, 3, 2, 2))});   // where we are, in blocks
        e.op(MUL, {dst(M, XY), tmp(G, sw(0, 1, 0, 0)), tmp(G, sw(3, 2, 0, 0))});
        e.op(ADD, {dst(M, X), tmp(M, all(0)), neg(tmp(M, all(1)))});                 // a pixel's area, square metres
        e.op(MAX, {dst(M, X), mag(tmp(M, all(0))), cb(13, 2, all(0))});
        e.op(LOG, {dst(M, X), tmp(M, all(0))});
        e.op(MAD, {dst(M, X), tmp(M, all(0)), num(0.5f), cb(13, 1, all(2))});
        e.op(MAX, {dst(L, XYZW), tmp(K, kXYZW), num(1e-6f)});
        e.op(LOG, {dst(L, XYZW), tmp(L, kXYZW)});
        e.op(ADD, {dst(L, XYZW), tmp(L, kXYZW), tmp(M, all(0))});
        if (mud) {
            e.op(MAX, {dst(ML, XY), tmp(MK, sw(0, 1, 0, 0)), num(1e-6f)});
            e.op(LOG, {dst(ML, XY), tmp(ML, sw(0, 1, 0, 0))});
            e.op(ADD, {dst(ML, XY), tmp(ML, sw(0, 1, 0, 0)), tmp(M, all(0))});
            e.op(MOV | SAT, {dst(ML, ZW), in((uint32_t)lay.mud, sw(0, 0, 0, 2))});
        }
        // M: how deep we are, the ground's height there, and both one step back.
        e.op(MOV, {dst(M, XYZW), num(0, 1, 0, 1)});
        e.op(LOOP, {});
        e.op(ADD, {dst(D, Z), num(1), neg(cb(13, 0, all(1)))});
        e.op(ADD, {dst(D, Z), tmp(D, all(2)), neg(tmp(M, all(0)))});
        e.op(MUL, {dst(D, ZW), tmp(S, sw(0, 0, 0, 1)), tmp(D, all(2))});             // metres from the mesh's point
        e.op(MAD, {dst(U, XY), tmp(D, sw(2, 3, 0, 0)), tmp(B, sw(2, 3, 0, 0)), tmp(B, sw(0, 1, 0, 0))});
        for (uint32_t i = 0; i < 4; ++i) {
            if (!layer[i]) continue;
            e.op(MUL, {dst(V, XY), tmp(U, sw(0, 1, 0, 0)), cb(4, 4, all(i))});
            e.op(SAMPLE_L, {dst(V, i ? (uint32_t)WW : (uint32_t)Z), tmp(V, sw(0, 1, 0, 0)), W{tex(36 + i)[0] & ~(0xffu << 4) | all(3) << 4, 36 + i},
                            smp(kGroundRelief), tmp(L, all(i))}, true);
            if (!i) continue;
            e.op(ADD, {dst(V, WW), tmp(V, all(3)), neg(tmp(V, all(2)))});
            e.op(MAD, {dst(V, Z), tmp(V, all(3)), tmp(T, all(i - 1)), tmp(V, all(2))});
        }
        if (mud) {
            e.op(ADD, {dst(U, XY), in(lay.mudUv, sw(2, 3, 0, 0)), tmp(D, sw(2, 3, 0, 0))});
            for (uint32_t i = 0; i < 2; ++i) {
                e.op(MUL, {dst(V, XY), tmp(U, sw(0, 1, 0, 0)), tmp(MK, all(i))});
                e.op(SAMPLE_L, {dst(U, i ? (uint32_t)WW : (uint32_t)Z), tmp(V, sw(0, 1, 0, 0)), W{tex(40 + i)[0] & ~(0xffu << 4) | all(3) << 4, 40 + i},
                                smp(kGroundRelief), tmp(ML, all(i))}, true);
            }
            e.op(ADD, {dst(U, WW), tmp(U, all(3)), neg(tmp(U, all(2)))});
            e.op(MAD, {dst(U, Z), tmp(U, all(3)), tmp(ML, all(3)), tmp(U, all(2))});
            e.op(ADD, {dst(U, Z), tmp(U, all(2)), neg(tmp(V, all(2)))});
            e.op(MAD, {dst(V, Z), tmp(U, all(2)), tmp(ML, all(2)), tmp(V, all(2))});
        }
        e.op(MOV, {dst(M, Y), tmp(V, all(2))});
        e.op(ADD, {dst(V, X), tmp(M, all(0)), tmp(M, all(1))});
        e.op(LT, {dst(V, X), tmp(V, all(0)), num(0.9999f)});                         // on only while it is known to be above:
        e.op(BREAKC, {one(V, 0)});                                                   // not-a-number ends it too
        e.op(MOV, {dst(M, ZW), tmp(M, sw(0, 0, 0, 1))});
        e.op(ADD, {dst(M, X), tmp(M, all(0)), cb(13, 1, all(1))});
        e.op(ENDLOOP, {});
        // Between the last step above the ground and the first one in it.
        e.op(ADD, {dst(V, X), tmp(M, all(2)), tmp(M, all(3))});
        e.op(ADD, {dst(V, X), num(1), neg(tmp(V, all(0)))});                         // still above by
        e.op(ADD, {dst(V, Y), tmp(M, all(0)), neg(tmp(M, all(2)))});                 // the step
        e.op(ADD, {dst(V, Z), tmp(M, all(0)), tmp(M, all(1))});
        e.op(ADD, {dst(V, Z), tmp(V, all(2)), num(-1)});                             // in by
        e.op(ADD, {dst(V, Z), tmp(V, all(2)), tmp(V, all(0))});
        e.op(MAX, {dst(V, Z), tmp(V, all(2)), num(1e-4f)});
        e.op(DIV | SAT, {dst(V, X), tmp(V, all(0)), tmp(V, all(2))});
        e.op(MAD, {dst(V, X), tmp(V, all(0)), tmp(V, all(1)), tmp(M, all(2))});
        e.op(ADD, {dst(V, X), neg(tmp(V, all(0))), num(1)});
        e.op(ADD, {dst(V, X), tmp(V, all(0)), neg(cb(13, 0, all(1)))});              // above the mesh, in heights
        e.op(MUL, {dst(SH, XY), tmp(S, sw(0, 1, 0, 0)), tmp(V, all(0))});
        e.op(MAD, {dst(SH, Z), tmp(V, all(0)), tmp(D, all(1)), num(1)});
        e.op(ENDIF, {});
    };

    for (const Range& r : ins) {
        const uint32_t* t = &w[r.at];
        const uint32_t tx = r.op == 69 ? t[r.len - 3] : 0;
        const bool ours = r.op == 69 && (t[r.len - 1] == kGroundColour || t[r.len - 1] == kGroundRelief);
        if (!ours) {
            out.insert(out.end(), t, t + r.len);
            if (r.op == 104) out.back() = n + count;
            if (r.at + r.len == afterCb)
                out.insert(out.end(), {89u | 4u << 24, 2u | 1u << 2 | kXYZW << 4 | 8u << 12 | 2u << 20, 13u, 3u});
            continue;
        }
        const size_t head = r.len - 8;
        if (r.at == firstRead) {
            e.ext.assign(t + 1, t + head);
            preamble();
        }
        const uint32_t i = (tx - 30) % 6;
        const W per = i < 4 ? tmp(K, all(i)) : tmp(MK, all(i - 4));
        const W to(t + head, t + head + 2), uv(t + head + 2, t + head + 4);
        e.op(MUL, {dst(D, XYZW), tmp(G, kXYZW), per});
        e.op(MAD, {dst(U, XY), tmp(SH, sw(0, 1, 0, 0)), per, uv});
        e.op(SAMPLE_D, {to, tmp(U, sw(0, 1, 0, 0)), W(t + head + 4, t + head + 6), W(t + head + 6, t + head + 8),
                        tmp(D, sw(0, 1, 0, 0)), tmp(D, sw(2, 3, 0, 0))}, true);
        if (tx < 36) {
            uint32_t mask = 0;                                                       // where red, green and blue went
            for (uint32_t c = 0; c < 4; ++c)
                if ((to[0] >> (4 + c)) & 1 && ((t[head + 4] >> (4 + 2 * c)) & 3) != 3) mask |= 1u << c;
            if (mask) e.op(MUL, {dst(to[1], mask), tmp(to[1], kXYZW), tmp(SH, all(2))});
        }
    }
    out[1] = (uint32_t)out.size();
    w.swap(out);
    return true;
}

} // namespace hooks
