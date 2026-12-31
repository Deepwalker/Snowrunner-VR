#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// THE FOG LOOKED ANOTHER WAY IN EACH EYE.
//
// Some passes go over the whole screen and work out where in the world a pixel is from its
// depth and a direction, which the game gives them as the four corners of the view
// (g_vFrustumDirs). It works those out for a view that is even about its middle. With an
// off-centre projection it is not: the picture leans to one side in one eye and to the
// other side in the other, and the corners do not.
//
// So the fog was laid by a place some 15 degrees off, and off the other way in the other
// eye. The glow of the sun in it stood at two places; far shores were a tenth brighter in
// one eye; and their outlines, dark in one eye and pale in the other, looked lit.
//
// Measured in a pair of frames of one moment, 150 - 350 m away: the eyes differ by 11.4 of
// 255 in the same direction of the world, and by 1.0 in the same direction of the even view
// -- which is the one the fog went by.
//
// It is not only the lean. The corners are of another width as well: the picture is 94
// degrees across, 54 one way and 40 the other, and the corners say 100. So with the lean
// put right the low fog still stood some 2 degrees off between the eyes, further apart than
// anything can be, and lay on the picture like dirt on a glass.
//
// So the passes leave the corners alone. They take the place on the screen, and the matrix
// the picture was drawn with, and work the direction out from these:
//
//   fog over the scene       2 pixel shaders   PostProcess
//   low fog                  2 pixel shaders   VolumeFog
//   reflections in water     2 pixel shaders   WaterWaves
//   light on ground decals   1 vertex shader   TerrainDecals
//
// THE LOW FOG HAD NO DEPTH. Its pass walks 128 steps along the ray whatever is in the way,
// through the truck and under the ground, and the pass that lays it over the scene makes it
// fainter by the distance. On a monitor that passes for fog. With two eyes one sees where a
// wisp is, and it is behind the thing it covers. Now the walk stops at the scene's depth,
// and what was gathered counts for the whole walk, so even fog looks as it did.
// Its wisps also stay where they are in the world when the head moves.
//
// That needs the depth (t80) in a pass the game does not give it to. shader_cull.cpp sees
// to it; without it the walk goes on to the end, as before.
namespace hooks {

// True and `out` filled if this is such a shader and it was rewritten. `lowFog`: it is the
// low fog's, and wants the depth in t80.
bool frustum_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out, bool* lowFog = nullptr);

// The pass that lays the low fog over the scene, which has the depth in t80.
bool fog_overlay(const void* bytecode, size_t len);

} // namespace hooks
