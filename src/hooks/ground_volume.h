#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// THE GROUND'S RELIEF, SEEN FROM WHERE THE EYE IS.
//
// The game's terrain is a coarse mesh with flat pictures of stones and clods laid on
// it. The heights are in there all the same: every relief texture carries one in its
// alpha, and the terrain shader already uses them to decide which layer shows where two
// meet. So the 336 shaders that draw the terrain itself get a short search in front of
// their first layer read: follow the line of sight down through the blended heights
// (parallax occlusion mapping) and read all the layers where it lands. Near things then
// stand in front of what is behind them, each eye from its own place.
//
// One shift in metres serves every layer, so the layers stay in register whatever their
// tiling. The mesh stands at the middle of the relief: the ground neither rises nor
// sinks, and wheels stay where they were. The colour is lifted a little on the heights
// and lowered in the hollows. It fades out with distance, where a pixel is larger than
// what it would show.
//
// Only what is wide enough is raised: heights are read no finer than 9 cm. The same 16 cm
// serve every texture, and asphalt and gravel carry full-height grain a centimetre or two
// wide -- which stood up as pillars and made a road look like fur. Mud, clods and rocks are
// larger than that and look as they did.
//
// Everything it is told comes through constant buffer 13, which nothing in the game
// uses. Unbound it reads as zeros, and that is "off".
namespace hooks {

struct GroundLayout {        // from the shader's own reflection data
    bool     terrain = false;            // one of the 336
    int      mud = -1;                   // input register: .x how much mud, .z which of its two layers
    uint32_t position = 0, normal = 1, mudUv = 2;
};

// b13. float4 x 3.
struct GroundVolumeCb {
    float height = 0.0f;                 // metres from the lowest to the highest; 0 = off
    float level = 0.45f;                 // which height lies on the mesh
    float farEnd = 25.0f, fadeInv = 0.1f;
    float cavity = 0.0f;                 // how much darker the hollows are
    float step = 1.0f / 16.0f;
    float lod = 11.0f;                   // log2 of a layer's size, plus the bias
    float grazing = 0.2f;                // the shallowest slope of view followed
    float grain = 1e-12f;                // square metres: heights are read no finer than this
    float unused[3] = {};
};

GroundLayout ground_layout(const uint8_t* dxbc, size_t len);
// `w`: the shader's tokens, layers already on s12 and s13. False: nothing was changed.
bool ground_add_volume(std::vector<uint32_t>& w, const GroundLayout& lay);

} // namespace hooks
