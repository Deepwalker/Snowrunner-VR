#pragma once
struct IDXGISwapChain;

// TEXTURES AS SHARP AS THE UPSCALED IMAGE.
//
// The GPU picks a texture's mip level from how many texels a RENDER pixel
// covers. Under upscaling the game renders smaller than what is shown -- 67% a
// side at Quality -- so it picks blurrier mips than the final image has room
// for, and no upscaler can put back what was never sampled. Both vendors ask for
// the same cure, a negative mip bias of log2(render / output) on the scene's
// samplers.
//
// HOW MUCH OF IT IS A SETTING, AND OFF BY DEFAULT. Finer mips are finer than a
// single render resolves, and lean on the upscaler to settle them; when it does
// not, ground and foliage crawl.
//
// The game's sampler objects are left alone. PSSetSamplers hands the context a
// copy with the bias in it, for the samplers materials use: mipmapped, tiling,
// not a shadow comparison. Clamped ones are the screen passes and look-up
// tables, and are passed on as they are. Off, or without an upscaler, nothing is
// substituted at all.
namespace hooks {

// PSSetSamplers on the immediate and deferred contexts. Idempotent.
bool install_texture_detail(IDXGISwapChain* swapchain);

// Once per Present: the bias for the sizes in use now.
void texture_detail_on_present();

// How much of that bias, 0 (the game's own textures) - 1; the Upscaling tab's
// "Texture detail". Live.
float texture_detail();
void  set_texture_detail(float amount);

// The ground (ground_shader.h) does not take part in it: finer mips only make it
// noisier. Its colour and relief have a bias of their own, 0 as the game has it;
// below -9 leaves one as it was. Not saved.
bool ground_samplers_ready();
void set_ground_bias(float colour, float relief);

// TREES, 0 (no finer than the rest) - 1, on top of the texture detail above; the
// Upscaling tab's "Tree detail". Near ones: the cut-out of their needles, on a slot
// of its own (tree_shader.h). Far ones: past some 40 m a tree is a flat picture,
// drawn by the game's only shaders that read s4, a sampler that does not tile -- so
// it is told by its slot, and gets the texture detail with the rest. Live.
float tree_detail();
void  set_tree_detail(float amount);

} // namespace hooks
