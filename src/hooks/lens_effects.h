#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// THE CAMERA'S LENS, WHICH A HEADSET DOES NOT HAVE.
//
// The game draws its picture as if through a camera. All of that is laid out by the place
// on the SCREEN, or made of what is on it. In a headset each eye has a screen of its own,
// and with an off-centre projection the same place on it is another direction: a bright
// spot by the right edge dazzles one eye and is somewhere else in the other. And a real
// eye behind real lenses makes its own glare; the game's on top of it is a veil.
//
// Taken out, each by one instruction of the pass that puts it into the picture:
//
//   LastPass   256 shaders. Blurred dirt on the glass (env_camera_bokeh); the bright parts
//              of the scene mirrored through the middle of the screen, seen through that
//              dirt; a white haze over the middle (sfx_flare_vignette); the glow of the
//              sky; film grain; and the vignette. That one darkens the corners, and the
//              same piece of sky is nearer to the corner in one eye than in the other: in
//              frames taken from the headset, up to 1.3 times as bright in one eye.
//   Bloom      16, the tone mapping: a blurred copy of the picture added over the sharp one.
//   SunShafts  6: rays from the sun, blurred across the screen from the place it has there,
//              which is another one in each eye, or outside of one of them.
//   DepthBlur  2: near and far out of focus. An eye does that by itself.
//
// The sun, the sky, fog, weather and the colours are the world's, and stay.
namespace hooks {

enum class LensPart { None, LastPass, Bloom, SunShafts, DepthBlur };

// What the shader was, with `out` filled, or None and nothing done.
LensPart lens_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out);

} // namespace hooks
