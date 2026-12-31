#pragma once
#include <d3d11.h>
#include <cstddef>

// THE LOW FOG, DRAWN ANEW.
//
// The game draws it in two passes. The first walks 128 steps along the ray in a small
// picture, whatever is in the way, through the truck and under the ground. The second
// stretches that over the scene and makes it fainter by the distance. The pattern goes by the
// distance from the camera too, not by the place. On a monitor it passes for fog. In a
// headset it is a layer on the picture: it is not where the things are that it covers, it
// comes along with the head, and its corners are not those the picture was drawn with.
//
// (Stopping the walk at the scene's depth, tried first, cut the small picture along every
// outline: squares, borders round things, and trembling as the outlines moved.)
//
// Here the first pass is only listened to: its textures and numbers are kept, and nothing is
// drawn. In place of the second, one pass works the fog out for every pixel of the full
// picture, from the eye to what the pixel shows:
//
//   the density    the game's own: how high above the fog's ground, and the drifting pattern,
//                  which stays with the place in the world;
//   its ground     the game's map has a value every 3 - 4 m, in 250 levels. That shows as
//                  squares now that nothing blurs it, so it is smoothed, once for a map;
//   the light      the game's own: the light map, the shadow below it, the headlights;
//   the sum        32 steps between the eye and the surface, denser near the eye. They slide
//                  with the distance, so there are no bands and no noise is needed.
//
// Whatever is missing -- another shader after a patch of the game, a texture that is not
// there -- the game's two passes are drawn as they were.
namespace lowfog {

enum class Pass { None, Walk, WalkDeep, Overlay };      // WalkDeep: with headlights in it

// Which of them a pixel shader is, by the names of what it reads.
Pass pass_of(const void* bytecode, size_t len);

// A pixel shader was made, `ours` if it was one of the mod's own. Its address may have
// belonged to another before.
void created(ID3D11Device* dev, ID3D11PixelShader* ps, Pass pass);

// The pixel shader this thread draws with from here on.
void bound(ID3D11PixelShader* ps);

// Before a draw. True: it is done, do not draw it.
bool replace_draw(ID3D11DeviceContext* ctx, void (*draw)(void*), void* arg);

} // namespace lowfog
