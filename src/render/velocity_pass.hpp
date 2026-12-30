#pragma once
#include <d3d11.h>
#include <cstdint>

// THE TRUCK'S OWN MOTION, MEASURED FROM THE RIGHT EYE.
//
// The game writes where every moving surface was a frame ago into its velocity
// buffer, in pixels, by projecting it through its previous camera
// (g_tmViewProjPrev). Under AER that camera is the OTHER EYE, and with the
// off-centre projection the two eyes' images sit some 380 px apart at 1584 --
// while the buffer holds 256 at the most, 8 bits, coarser the longer the vector.
// So nearly every vector on the truck was cut off: measured on a parked truck
// (2026-12-29), over half of the cab carried vectors 130 to 250 px wrong and the
// rest several, with the world outside correct to a quarter of a pixel. The
// upscaler then has no history on exactly the thing being looked at, and the cab
// and the truck's bed shimmer and crawl.
//
// So while the velocity buffer is being drawn, the shaders are given a copy of
// the camera buffer whose previous camera is where THIS eye would have been in
// the previous render. The vectors shrink to the motion itself, where the
// encoding is finest. Only those draws: water and reflections read the same
// matrix to find things in the previous IMAGE, which really is the other eye's.
//
// The matrix goes to the vectors' shader (render/mv_shader.hpp) in the same GPU
// buffer it was drawn with, tagged with the camera build, so the two cannot
// disagree about which was used. Only for the upscalers: the game's own TAA
// wants the vectors as they were.
namespace velocitypass {

// What both sides read; b1 of the vectors' shader.
struct Virt {
    float    vp[16];        // world -> clip as given to the game
    float    vpRel[16];     // the same with the world moved to o
    float    invRel[16];    // and back
    float    oHi[4], oLo[4];
    uint32_t build; uint32_t pad[3];
};

// After the game binds render targets, and before each of its draws.
void on_targets(ID3D11DeviceContext* ctx, UINT n, ID3D11RenderTargetView* const* rtvs);
void before_draw(ID3D11DeviceContext* ctx);

// At the resolve: which texture holds the velocities, and the camera of the
// render just finished, for the next one. `view` row-major, `cam` its position.
void resolved(ID3D11Device* dev, ID3D11Resource* velocity, uint32_t build, int eye,
              uint32_t moment, bool synched, const double view[16], const double cam[3]);
// No upscaler reads the vectors: leave the game's draws alone.
void stand_down();
// The shader found the game's vectors do not come from this matrix after all.
void give_up(const char* why);

ID3D11Buffer* virt_buffer();   // null until a velocity pass has been drawn with it
uint32_t take_draws();         // draws given the copy since the last call, for the log

} // namespace velocitypass
