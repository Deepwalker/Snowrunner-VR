#pragma once
#include <d3d11.h>
#include <cstdint>

// LOOKING AT THE PICTURE WITHOUT WEARING THE HEADSET. Two things for whoever is
// debugging the image from the desk while somebody else drives:
//
//  - A RECORDING of what the upscaler is given, frame after frame at full speed:
//    the game's frame, its vectors and depth, the shift, and what came out. Played
//    back through the same upscaler offline, it says which side of it a fault is
//    on. The middle 1024x1024 of the render, kept in memory until the last frame.
//
//  - A REMOTE: a file named "mod_remote" beside the DLL, one command to a line,
//    carried out and deleted. Nothing it changes is saved to the config.
//      method off|dlss|fsr3|fsr4     quality native|quality|balanced|...
//      sharpness 0-1                 detail 0-1
//      shift on|off                  (render/frame_jitter.hpp)
//      record N                      N frames of the above, up to 48
//      dump                          one full-size pair (render/frame_dump.hpp)
//
// Costs a look for the file four times a second, and nothing else while idle.
namespace capture {

struct Frame {
    ID3D11Texture2D* in = nullptr;      // render size
    ID3D11Texture2D* motion = nullptr;
    ID3D11Texture2D* depth = nullptr;
    ID3D11Texture2D* out = nullptr;     // output size
    int      eye = 0;
    uint32_t w = 0, h = 0, ow = 0, oh = 0;
    float    jx = 0.0f, jy = 0.0f, nearZ = 0.0f, farZ = 0.0f, vfov = 0.0f, frameMs = 0.0f;
    bool     reset = false;
    uint32_t vecMode = 0;
    const double* vpJ = nullptr;        // 16 each, the render's camera with and
    const double* vpU = nullptr;        // without its shift
    const double* cam = nullptr;        // 3
};
void frame(ID3D11DeviceContext* ctx, const Frame& f);

void on_present();

} // namespace capture
