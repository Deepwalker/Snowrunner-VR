#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// THE CAMERA'S LENS, WHICH A HEADSET DOES NOT HAVE.
//
// The game's last pass over the picture draws it as if through a camera: blurred spots of
// dirt on the glass (env_camera_bokeh), the bright parts of the scene mirrored through the
// middle of the screen, seen through the same dirt, and a white haze over the middle
// (sfx_flare_vignette). They get strong towards a low sun.
//
// All of it is laid out by the place on the SCREEN. In a headset each eye has a screen of
// its own, and with an off-centre projection the same place on it is another direction. So
// a bright spot by the right edge dazzles one eye and is somewhere else in the other, and
// the two never become one picture.
//
// The 256 pixel shaders of that pass get black for the two textures. What the light does
// in the world -- the sun, its glow in the sky, bloom, fog -- is not here and stays.
//
// THE VIGNETTE is of the same kind: the corners of the screen are darkened, and the same
// piece of sky is nearer to the corner in one eye than in the other. Measured in frames
// taken from the headset: up to 1.3 times as bright in one eye as in the other. The 128 of
// the shaders that have it get 0 for its strength.
namespace hooks {

// True and `out` filled if this is such a shader and it was rewritten.
bool lens_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out);

} // namespace hooks
