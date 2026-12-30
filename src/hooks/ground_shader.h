#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11PixelShader;

// THE GROUND GETS SAMPLERS OF ITS OWN.
//
// Every one of the game's 1108 terrain shaders reads its six colour layers and
// their six relief (normal) layers through one sampler, s10 -- the same one the
// rest of the world's materials use. So the ground could only ever be sharpened
// or calmed together with everything else, and it wants the opposite: gravel and
// mud are noise at the limit of a render pixel, finer mips turn them into more
// noise, and the upscaler answers that by averaging it into mush. Measured on
// one patch of ground (2026-12-29): finer mips put a third more fine detail into the
// render and left up to 14% LESS of it after FSR 4.
//
// So the shaders are given back to the driver with the colour layers on s12 and
// the relief on s13 -- slots nothing in the game's 6704 shaders uses -- and
// hooks/texture_detail.cpp binds both whenever the game binds s10. Nothing else
// in them changes. Any shader that does not look exactly as expected is passed
// on untouched.
namespace hooks {

constexpr uint32_t kGroundShared = 10, kGroundColour = 12, kGroundRelief = 13;

// True and `out` filled if this is a terrain shader and it was rewritten; `volume`
// says whether it got the relief of ground_volume.h as well.
bool ground_patch(const void* bytecode, size_t len, std::vector<uint8_t>& out, bool* volume = nullptr);
// The checksum a DXBC container carries at byte 4.
void dxbc_checksum(const uint8_t* dxbc, size_t len, uint32_t out[4]);

void ground_mark(ID3D11PixelShader* ps);        // one that was rewritten
// One line in the log about the ground being drawn: its textures' real sizes and
// how large they are laid. Costs a flag test per draw until asked for.
void ground_ask_info();
void ground_before_draw(ID3D11DeviceContext* ctx);
void ground_on_present(ID3D11DeviceContext* imm);

// The relief, 0 (flat, as the game has it) - 1. Live; the config's GroundVolume.
float ground_volume();
void  set_ground_volume(float amount);
// For trying things out over the remote: metres of height, metres it reaches, hollows.
void  ground_volume_tune(const char* what, float value);
// Binds what it reads; called wherever the ground's samplers are.
void  ground_bind(ID3D11DeviceContext* ctx);
void  ground_volume_start(ID3D11Device* dev);

} // namespace hooks
