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
// The passes get the lean from the matrix the picture was drawn with, and add it:
//
//   fog over the scene       2 pixel shaders   PostProcess
//   low fog                  2 pixel shaders   VolumeFog
//   reflections in water     2 pixel shaders   WaterWaves
//   light on ground decals   1 vertex shader   TerrainDecals
//
// With no lean -- the menus, the mirrors, OffcenterProjection off -- what they add is 0.
namespace hooks {

// True and `out` filled if this is such a shader and it was rewritten.
bool frustum_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out);

} // namespace hooks
