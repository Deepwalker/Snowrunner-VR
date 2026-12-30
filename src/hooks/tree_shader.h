#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// NEEDLES AND LEAVES CUT OUT FINER.
//
// A tree's branch is a flat card with needles drawn on it, and the game cuts them
// out before it draws them: one pass writes depth, and only where the picture's
// alpha is above a half. The colour pass then fills what is there. That one read
// decides the shape of every crown, and it picks its mip as any texture does --
// where a needle is already averaged with the gap beside it. Above a half: a
// solid clump. Below: nothing. The upscaler gets clumps and smooths them into
// brush strokes, and no sharpening makes needles of those again.
//
// Read some mips finer, the cut is the needles' own, too thin for one render to
// hold but in a different place each time the camera jitters, and adding that up
// is what the upscaler is for. Measured on the game's own pine through FSR 4
// (2026-12-30): likeness to a 64-sample picture 0.44 -> 0.67 at a bias of -1.8,
// at no cost that shows. A threshold with noise in it was tried and was worse:
// the upscaler averages the noise into mush.
//
// So the four shaders of that pass (of the game's 6704) read alpha through s14,
// a slot nothing in the game uses, and hooks/texture_detail.cpp binds it whenever
// the game binds s5. Shadows, grass and the colour are left as they are.
namespace hooks {

constexpr uint32_t kLeafShared = 5, kLeafCut = 14;

// True and `out` filled if this is such a shader and it was rewritten.
bool tree_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out);

} // namespace hooks
