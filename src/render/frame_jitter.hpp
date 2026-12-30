#pragma once
#include <cstdint>

// THE SUB-PIXEL SHIFT OF EACH RENDER, made fit for an upscaler and for two eyes.
//
// A temporal upscaler builds the pixels a render does not have out of renders
// shifted by fractions of a pixel, and needs those shifts spread over the whole
// pixel. The game's do not: a 16-step Halton (2,3) sequence at half size, within
// +-0.25 px. That does for its own TAA on a monitor. Under Alternate Eye it does
// not do at all: the eyes take the steps in turn, and in base 2 the even steps
// are the lower half of the range and the odd ones the upper -- one eye is only
// ever shifted left, the other only ever right. Each eye then has a strip a
// quarter of a pixel wide to work with, a different one, and resolves fine
// texture into its own moire: ground and metal crawl, and the two eyes do not
// agree on what they show. No setting reaches it.
//
// So the mod adds the difference between the shift an eye SHOULD have next --
// its own full +-0.5 px sequence -- and the one the game is about to use, in the
// projection it already writes (PROJ LOCK, viewbuild_hook.cpp). Nothing needs
// telling: whatever ends up in the camera is measured off the finished matrices
// at the TAA resolve (dlss.cpp, read_camera), the added part included. A wrong
// guess at the game's step only makes that render's shift a worse one.
//
// Only while an upscaler really takes the TAA's place: the game's own TAA does
// not know of the extra shift and would smear by it.
namespace framejitter {

// What to add to the projection of camera build number `build`, for `eye`, in
// NDC. The same answer however often one build asks. False: leave it alone.
bool offset(uint32_t build, int eye, float& ndcX, float& ndcY);

// An upscaler took the render of that build: its whole shift, as measured
// (render pixels, x right, y down), the render size and the size it is brought
// up to.
void measured(uint32_t build, int eye, double px, double py, uint32_t w, uint32_t h,
              uint32_t outW);

void on_present();

// Off = the game's own shift alone. Not a setting: for comparing the two.
void set_enabled(bool on);

} // namespace framejitter
