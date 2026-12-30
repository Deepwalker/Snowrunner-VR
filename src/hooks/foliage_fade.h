#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

struct IDXGISwapChain;

// THE CIRCLE IN THE BUSHES.
//
// The game thins foliage out near the camera, so that a bush does not hide the truck:
// half of its softer pixels are dropped where a vertex is nearer than
//
//     6 m + 6 m * sqrt(1 - (x*x + y*y) / 2)      x, y: clip space, not divided by w
//
// The second part is a tube along the middle of the SCREEN, twice as deep as the rest.
// On a monitor it is about half a metre wide and points at the truck. In a headset it
// is over three times wider, for the field of view is; it moves over the bushes with
// the head; and with an off-centre projection the middle of the screen is another
// direction in each eye. What is seen is a dark circle in either eye, and the two do
// not meet.
//
// So the 15 vertex shaders (of the game's 6704) that work it out get a 0 for that
// second 6. What is left goes by the distance from the eye alone, the same for both.
namespace hooks {

// True and `out` filled if this is such a shader and it was rewritten.
bool fade_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out);

// CreateVertexShader. Idempotent; before the game makes its shaders.
bool install_foliage_fade(IDXGISwapChain* swapchain);

} // namespace hooks
