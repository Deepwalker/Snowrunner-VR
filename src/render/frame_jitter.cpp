#include "render/frame_jitter.hpp"
#include "common/log.h"

#include <windows.h>
#include <algorithm>
#include <cmath>

namespace framejitter {
namespace {

float halton(uint32_t i, uint32_t base)
{
    float f = 1.0f, r = 0.0f;
    for (; i; i /= base) { f /= (float)base; r += f * (float)(i % base); }
    return r;
}

// The game's own step k, render pixels. Read off its cameras: x -0.250..+0.219,
// y -0.194..+0.250 is exactly this.
constexpr uint32_t kGameSteps = 16;
float game_x(uint32_t k) { return (halton(k % kGameSteps, 2) - 0.5f) * 0.5f; }
float game_y(uint32_t k) { return (0.5f - halton(k % kGameSteps, 3)) * 0.5f; }

struct Added { uint32_t build = 0; int eye = 0; float x = 0.0f, y = 0.0f; };   // build 0: empty
constexpr int kRing = 8;

SRWLOCK  g_lock = SRWLOCK_INIT;
Added    g_ring[kRing];
int      g_newest = 0;
uint32_t g_step[2] = {};           // each eye's place in its own sequence
bool     g_known = false;          // build g_gameBuild was at the game's step g_gameStep
uint32_t g_gameStep = 0, g_gameBuild = 0;
bool     g_running = false;
bool     g_enabled = true;
int      g_idle = 0;               // Presents since the last upscaled render
uint32_t g_w = 0, g_h = 0, g_phases = 18;

// for the log
uint32_t g_n = 0, g_guessed = 0;
float    g_lo[2][2], g_hi[2][2];
ULONGLONG g_logAt = 0;

} // namespace

bool offset(uint32_t build, int eye, float& ndcX, float& ndcY)
{
    eye &= 1;
    AcquireSRWLockExclusive(&g_lock);
    const bool ok = g_enabled && g_running && build && g_w && g_h;
    if (ok) {
        Added* a = &g_ring[g_newest];
        if (a->build != build || a->eye != eye) {
            g_newest = (g_newest + 1) % kRing;
            a = &g_ring[g_newest];
            const uint32_t s = g_step[eye]++ % g_phases + 1;
            const uint32_t k = g_gameStep + (build - g_gameBuild);   // one step a build
            a->build = build;
            a->eye   = eye;
            a->x = halton(s, 2) - 0.5f - (g_known ? game_x(k) : 0.0f);
            a->y = halton(s, 3) - 0.5f - (g_known ? game_y(k) : 0.0f);
        }
        ndcX =  2.0f * a->x / (float)g_w;
        ndcY = -2.0f * a->y / (float)g_h;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void measured(uint32_t build, int eye, double px, double py, uint32_t w, uint32_t h,
              uint32_t outW)
{
    eye &= 1;
    AcquireSRWLockExclusive(&g_lock);
    g_running = true;
    g_idle = 0;
    if (w != g_w || h != g_h)
        for (Added& a : g_ring) a.build = 0;      // pixels of another size
    g_w = w; g_h = h;
    // AMD's own rule for how many: 8 at native, times the area ratio.
    const float ratio = w ? (std::max)(1.0f, (float)outW / (float)w) : 1.0f;
    g_phases = (std::min)(72u, (std::max)(16u, (uint32_t)std::ceil(8.0f * ratio * ratio)));

    // What the game itself used: the whole less what was added to this build.
    float ax = 0.0f, ay = 0.0f;
    for (const Added& a : g_ring)
        if (build && a.build == build && a.eye == eye) { ax = a.x; ay = a.y; }
    bool found = false;
    for (uint32_t k = 0; k < kGameSteps && !found; ++k) {
        if (std::fabs(px - ax - game_x(k)) > 0.01 || std::fabs(py - ay - game_y(k)) > 0.01)
            continue;
        found = true;
        if (g_known && k == (g_gameStep + (build - g_gameBuild)) % kGameSteps) ++g_guessed;
        g_gameStep = k;
        g_gameBuild = build;
    }
    g_known = found;

    if (!g_n) for (int e = 0; e < 2; ++e) for (int c = 0; c < 2; ++c) { g_lo[e][c] = 9.0f; g_hi[e][c] = -9.0f; }
    ++g_n;
    const float v[2] = {(float)px, (float)py};
    for (int c = 0; c < 2; ++c) {
        g_lo[eye][c] = (std::min)(g_lo[eye][c], v[c]);
        g_hi[eye][c] = (std::max)(g_hi[eye][c], v[c]);
    }
    const ULONGLONG now = GetTickCount64();
    if (!g_logAt) g_logAt = now;
    if (now - g_logAt >= 10000) {
        VRLOG("frame shift: %u renders, the game's step foreseen in %u | left eye %+.2f..%+.2f / "
              "%+.2f..%+.2f px, right eye %+.2f..%+.2f / %+.2f..%+.2f px (%u steps each)", g_n,
              g_guessed, g_lo[0][0], g_hi[0][0], g_lo[0][1], g_hi[0][1], g_lo[1][0], g_hi[1][0],
              g_lo[1][1], g_hi[1][1], g_phases);
        g_logAt = now;
        g_n = g_guessed = 0;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void set_enabled(bool on)
{
    AcquireSRWLockExclusive(&g_lock);
    g_enabled = on;
    ReleaseSRWLockExclusive(&g_lock);
}

void on_present()
{
    AcquireSRWLockExclusive(&g_lock);
    if (g_running && ++g_idle > 4) { g_running = false; g_known = false; }
    ReleaseSRWLockExclusive(&g_lock);
}

} // namespace framejitter
