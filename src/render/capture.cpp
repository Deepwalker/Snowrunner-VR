#include "render/capture.hpp"
#include "render/dlss.hpp"
#include "render/frame_dump.hpp"
#include "render/frame_jitter.hpp"
#include "hooks/resolution_hook.h"
#include "hooks/texture_detail.h"
#include "hooks/ground_shader.h"
#include "common/log.h"

#include <windows.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace capture {
namespace {

constexpr UINT kCrop = 1024;
constexpr int  kMaxFrames = 48;

std::string beside_dll(const char* name)
{
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&beside_dll), &self);
    char path[MAX_PATH]{};
    GetModuleFileNameA(self, path, MAX_PATH);
    std::string p(path);
    return p.substr(0, p.find_last_of("\\/") + 1) + name;
}

struct Shot {
    ComPtr<ID3D11Texture2D> tex[4];
    std::string line;
};
std::vector<Shot> g_shots;   // Present thread only, like everything here
int  g_want = 0, g_warm = 0;
UINT g_cw = 0, g_ch = 0, g_co = 0, g_x = 0, g_y = 0, g_ox = 0, g_oy = 0;

ComPtr<ID3D11Texture2D> staging_like(ID3D11Device* dev, ID3D11Texture2D* src, UINT w, UINT h)
{
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    d.Width = w; d.Height = h;
    d.MipLevels = d.ArraySize = 1;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> t;
    dev->CreateTexture2D(&d, nullptr, &t);
    return t;
}

void write_out(ID3D11DeviceContext* ctx)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    char name[64];
    snprintf(name, sizeof(name), "inputs_%02u%02u%02u", st.wHour, st.wMinute, st.wSecond);
    const std::string dir = beside_dll(name);
    CreateDirectoryA(dir.c_str(), nullptr);
    auto data = std::make_shared<std::vector<char>>();
    std::string index;
    for (Shot& s : g_shots) {
        for (int i = 0; i < 4; ++i) {
            const UINT w = i == 3 ? g_co : g_cw, h = i == 3 ? g_co * g_ch / g_cw : g_ch;
            const size_t at = data->size();
            data->resize(at + (size_t)w * h * 4);
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(ctx->Map(s.tex[i].Get(), 0, D3D11_MAP_READ, 0, &m))) continue;
            for (UINT y = 0; y < h; ++y)
                std::memcpy(data->data() + at + (size_t)y * w * 4,
                            (const char*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
            ctx->Unmap(s.tex[i].Get(), 0);
        }
        index += s.line;
    }
    VRLOG("capture: %d frames of the upscaler's input -> %s", (int)g_shots.size(), name);
    g_shots.clear();
    std::thread([dir, data, index] {
        if (FILE* f = fopen((dir + "\\frames.bin").c_str(), "wb")) {
            fwrite(data->data(), 1, data->size(), f);
            fclose(f);
        }
        if (FILE* f = fopen((dir + "\\index.txt").c_str(), "wb")) {   // last: it is complete
            fwrite(index.data(), 1, index.size(), f);
            fclose(f);
        }
    }).detach();
}

void command(char* line)
{
    char key[32]{}, val[64]{};
    if (sscanf_s(line, "%31s %63s", key, (unsigned)sizeof(key), val, (unsigned)sizeof(val)) < 1) return;
    int n = 0;
    const char* did = "ok";
    if (!strcmp(key, "method") && dlss::method_from_key(val, n)) {
        dlss::set_method(n);
        hooks::request_resolution_apply();
    } else if (!strcmp(key, "quality") && dlss::quality_from_key(val, n)) {
        dlss::set_quality(n);
        hooks::request_resolution_apply();
    } else if (!strcmp(key, "sharpness")) {
        dlss::set_sharpness((float)atof(val));
    } else if (!strcmp(key, "detail")) {
        hooks::set_texture_detail((float)atof(val));
    } else if (!strcmp(key, "ground_colour")) {
        hooks::set_ground_bias((float)atof(val), -10.0f);
    } else if (!strcmp(key, "ground_relief")) {
        hooks::set_ground_bias(-10.0f, (float)atof(val));
    } else if (!strcmp(key, "trees")) {
        hooks::set_tree_detail((float)atof(val));
    } else if (!strcmp(key, "volume")) {
        hooks::set_ground_volume((float)atof(val));
    } else if (!strncmp(key, "volume_", 7)) {
        hooks::ground_volume_tune(key + 7, (float)atof(val));
    } else if (!strcmp(key, "ground_info")) {
        hooks::ground_ask_info();
    } else if (!strcmp(key, "shift")) {
        framejitter::set_enabled(strcmp(val, "off") != 0);
    } else if (!strcmp(key, "record")) {
        g_shots.clear();
        g_want = (std::min)(kMaxFrames, (std::max)(1, atoi(val)));
        g_warm = 0;
    } else if (!strcmp(key, "dump")) {
        framedump::request(1, true);
    } else {
        did = "NOT UNDERSTOOD";
    }
    VRLOG("remote: %s %s -- %s", key, val, did);
}

} // namespace

void frame(ID3D11DeviceContext* ctx, const Frame& f)
{
    if (!g_want || !ctx || !f.in || !f.motion || !f.depth || !f.out) return;
    if (g_shots.empty()) {
        // All of it made beforehand, then left alone for a second: the hitch must
        // not be in the recording.
        ComPtr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        g_cw = g_ch = (std::min)(kCrop, (std::min)(f.w, f.h) & ~3u);
        g_co = (UINT)((uint64_t)g_cw * f.ow / f.w);
        g_x = ((f.w - g_cw) / 2) & ~3u;
        g_y = ((f.h - g_ch) / 2) & ~3u;
        g_ox = (UINT)((uint64_t)g_x * f.ow / f.w);
        g_oy = (UINT)((uint64_t)g_y * f.oh / f.h);
        g_shots.resize(g_want);
        for (Shot& s : g_shots) {
            s.tex[0] = staging_like(dev.Get(), f.in, g_cw, g_ch);
            s.tex[1] = staging_like(dev.Get(), f.motion, g_cw, g_ch);
            s.tex[2] = staging_like(dev.Get(), f.depth, g_cw, g_ch);
            s.tex[3] = staging_like(dev.Get(), f.out, g_co, g_co);
            if (!s.tex[0] || !s.tex[1] || !s.tex[2] || !s.tex[3]) {
                VRLOG("capture: no memory for %d frames", g_want);
                g_shots.clear();
                g_want = 0;
                return;
            }
        }
        g_warm = -90;
        return;
    }
    if (g_warm < 0) { ++g_warm; return; }
    Shot& s = g_shots[g_warm];
    const D3D11_BOX in{g_x, g_y, 0, g_x + g_cw, g_y + g_ch, 1};
    const D3D11_BOX out{g_ox, g_oy, 0, g_ox + g_co, g_oy + g_co, 1};
    ctx->CopySubresourceRegion(s.tex[0].Get(), 0, 0, 0, 0, f.in, 0, &in);
    ctx->CopySubresourceRegion(s.tex[1].Get(), 0, 0, 0, 0, f.motion, 0, &in);
    ctx->CopySubresourceRegion(s.tex[2].Get(), 0, 0, 0, 0, f.depth, 0, &in);
    ctx->CopySubresourceRegion(s.tex[3].Get(), 0, 0, 0, 0, f.out, 0, &out);
    char b[2048];
    int n = snprintf(b, sizeof(b), "%d eye %d size %u %u %u %u crop %u %u %u %u shift %.6f %.6f reset %d "
                     "vec %u near %g far %g vfov %g ms %g", g_warm, f.eye, f.w, f.h, f.ow, f.oh, g_cw,
                     g_co, g_x, g_y, f.jx, f.jy, (int)f.reset, f.vecMode, f.nearZ, f.farZ, f.vfov,
                     f.frameMs);
    auto put = [&](const char* k, const double* v, int c) {
        n += snprintf(b + n, sizeof(b) - n, " %s", k);
        for (int i = 0; i < c && v; ++i) n += snprintf(b + n, sizeof(b) - n, " %.12g", v[i]);
    };
    put("vpj", f.vpJ, 16);
    put("vpu", f.vpU, 16);
    put("cam", f.cam, 3);
    s.line = std::string(b) + "\n";
    if (++g_warm >= g_want) {
        g_want = 0;
        write_out(ctx);
    }
}

void on_present()
{
    static ULONGLONG s_next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < s_next) return;
    s_next = now + 250;
    static const std::string s_path = beside_dll("mod_remote");
    if (GetFileAttributesA(s_path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    char text[1024]{};
    FILE* f = nullptr;
    if (fopen_s(&f, s_path.c_str(), "rb") || !f) return;
    fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    if (!DeleteFileA(s_path.c_str())) return;
    char* next = nullptr;
    for (char* l = strtok_s(text, "\r\n", &next); l; l = strtok_s(nullptr, "\r\n", &next)) command(l);
}

} // namespace capture
