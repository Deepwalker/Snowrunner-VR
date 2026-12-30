#include "render/fsr4_proton.hpp"
#include "common/log.h"

#include <windows.h>
#include <d3d12.h>
#include <MinHook.h>
#include <atomic>

namespace fsr4proton {
namespace {

constexpr GUID kIidFactory    = {0x014937ec, 0x9288, 0x446f, {0xa9, 0xac, 0xd7, 0x5a, 0x8e, 0x3a, 0x98, 0x4f}};
constexpr GUID kIidIntrinsics = {0xba019d53, 0xccab, 0x4cbd, {0xb5, 0x6a, 0x72, 0x30, 0xed, 0x43, 0x30, 0xad}};
constexpr GUID kIidDevice8    = {0xf714e11a, 0xb54e, 0x4e0f, {0xab, 0xc5, 0xdf, 0x58, 0xb1, 0x81, 0x33, 0xd1}};
constexpr GUID kIidVkd3dExt3  = {0x3aefa75c, 0xc9f3, 0x4b7f, {0xa1, 0x80, 0x5d, 0xf6, 0x95, 0xd0, 0x83, 0xbf}};

// vkd3d-proton's ID3D12DeviceExt3, as far as the one call wanted: 3 of IUnknown,
// 7 of Ext, 2 of Ext1, 4 of Ext2 come before SupportsAGSExtension.
constexpr int  kSlotSupportsAgs = 16;
constexpr UINT kAgsWmmaFp8Native = 101;   // "supported only if FP8 is supported natively by hardware"

bool native_fp8(IUnknown* dev)
{
    IUnknown* ext = nullptr;
    if (!dev || FAILED(dev->QueryInterface(kIidVkd3dExt3, reinterpret_cast<void**>(&ext))) || !ext)
        return false;
    using PFN = BOOL(STDMETHODCALLTYPE*)(IUnknown*, UINT);
    const auto supports = reinterpret_cast<PFN>((*reinterpret_cast<void***>(ext))[kSlotSupportsAgs]);
    const bool yes = supports(ext, kAgsWmmaFp8Native) != FALSE;
    ext->Release();
    return yes;
}

template <typename I>
struct Object : I {
    std::atomic<ULONG> refs{1};
    GUID iid;
    explicit Object(const GUID& id) : iid(id) {}
    virtual ~Object() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!IsEqualGUID(riid, iid) && !IsEqualGUID(riid, __uuidof(IUnknown))) return E_NOINTERFACE;
        AddRef();
        *out = static_cast<I*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = --refs;
        if (!n) delete this;
        return n;
    }
};

// --- IAmdExtD3DShaderIntrinsics ---
struct IIntrinsics : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInfo(void* info) = 0;
    virtual HRESULT STDMETHODCALLTYPE CheckSupport(UINT opcode) = 0;
    virtual HRESULT STDMETHODCALLTYPE Enable() = 0;
};
constexpr UINT kOpWaveMatrix = 0x1F, kOpFloat8Conversion = 0x20;

struct Intrinsics final : Object<IIntrinsics> {
    Intrinsics() : Object(kIidIntrinsics) {}
    HRESULT STDMETHODCALLTYPE GetInfo(void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckSupport(UINT op) override
    {
        return (op == kOpWaveMatrix || op == kOpFloat8Conversion) ? S_OK : E_NOTIMPL;
    }
    // vkd3d-proton recognises the intrinsics in the shaders themselves.
    HRESULT STDMETHODCALLTYPE Enable() override { return S_OK; }
};

// --- IAmdExtD3DDevice8 ---
struct WaveMatrixProperties {
    SIZE_T m, n, k;
    ULONG  a, b, c, result;
    BOOL   saturating;
};
constexpr ULONG kFp32 = 1, kFp8 = 11;

// The thirteen methods before the one that is asked for, in AMD's order. Nothing
// calls them -- FSR takes this interface for the matrix question alone.
struct IDevice8 : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const void*, const void*, REFIID, void**) = 0;
    virtual void    STDMETHODCALLTYPE PushMarker(void*, const char*) = 0;
    virtual void    STDMETHODCALLTYPE PopMarker(void*) = 0;
    virtual void    STDMETHODCALLTYPE SetMarker(void*, const char*) = 0;
    virtual HRESULT STDMETHODCALLTYPE CheckExtFeatureSupport(UINT, void*, SIZE_T) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const void*, const void*, REFIID, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreatePipelineState(const void*, const void*, REFIID, void**) = 0;
    virtual void    STDMETHODCALLTYPE SetPrimitiveTopology(void*, UINT) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateComputePipelineFromElf(void*, REFIID, void**) = 0;
    virtual void    STDMETHODCALLTYPE SetKernelArguments(void*, ULONG, ULONG, const void*) = 0;
    virtual void    STDMETHODCALLTYPE GetGpuRtInterfaceVersion(void*) = 0;
    virtual void    STDMETHODCALLTYPE GetGpuRtBinaryVersion(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateComputePipelineCrossCompile(const void*, REFIID, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetWaveMatrixProperties(SIZE_T* count, WaveMatrixProperties* out) = 0;
};

HRESULT none(void** out) { if (out) *out = nullptr; return E_NOTIMPL; }

struct Device8 final : Object<IDevice8> {
    Device8() : Object(kIidDevice8) {}
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const void*, const void*, REFIID, void** o) override { return none(o); }
    void    STDMETHODCALLTYPE PushMarker(void*, const char*) override {}
    void    STDMETHODCALLTYPE PopMarker(void*) override {}
    void    STDMETHODCALLTYPE SetMarker(void*, const char*) override {}
    HRESULT STDMETHODCALLTYPE CheckExtFeatureSupport(UINT, void*, SIZE_T) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const void*, const void*, REFIID, void** o) override { return none(o); }
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const void*, const void*, REFIID, void** o) override { return none(o); }
    void    STDMETHODCALLTYPE SetPrimitiveTopology(void*, UINT) override {}
    HRESULT STDMETHODCALLTYPE CreateComputePipelineFromElf(void*, REFIID, void** o) override { return none(o); }
    void    STDMETHODCALLTYPE SetKernelArguments(void*, ULONG, ULONG, const void*) override {}
    void    STDMETHODCALLTYPE GetGpuRtInterfaceVersion(void* v) override { if (v) *static_cast<ULONG*>(v) = 0; }
    void    STDMETHODCALLTYPE GetGpuRtBinaryVersion(void* v) override { if (v) *static_cast<ULONG*>(v) = 0; }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineCrossCompile(const void*, REFIID, void** o) override { return none(o); }
    // 16x16x16, FP8 times FP8 into FP32: the shape FSR 4's network is built of.
    HRESULT STDMETHODCALLTYPE GetWaveMatrixProperties(SIZE_T* count, WaveMatrixProperties* out) override
    {
        if (!count) return E_INVALIDARG;
        if (out && *count >= 1)
            *out = {16, 16, 16, kFp8, kFp8, kFp32, kFp32, FALSE};
        *count = 1;
        return S_OK;
    }
};

// --- IAmdExtD3DFactory: Proton's, with the two answers above added ---
struct IFactory : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateInterface(IUnknown* outer, REFIID riid, void** out) = 0;
};

struct Factory final : Object<IFactory> {
    IFactory* theirs;
    explicit Factory(IFactory* t) : Object(kIidFactory), theirs(t) {}
    ~Factory() override { theirs->Release(); }
    HRESULT STDMETHODCALLTYPE CreateInterface(IUnknown* outer, REFIID riid, void** out) override
    {
        if (!out) return E_POINTER;
        if (IsEqualGUID(riid, kIidDevice8))    { *out = static_cast<IDevice8*>(new Device8);       return S_OK; }
        if (IsEqualGUID(riid, kIidIntrinsics)) { *out = static_cast<IIntrinsics*>(new Intrinsics); return S_OK; }
        return theirs->CreateInterface(outer, riid, out);
    }
};

using PFN_CreateInterface = HRESULT(__cdecl*)(IUnknown* outer, REFIID riid, void** out);
PFN_CreateInterface real_CreateInterface = nullptr;

// Proton's own factory already answers for this device.
bool answered(IFactory* f, IUnknown* dev)
{
    IUnknown* p = nullptr;
    const HRESULT hr = f->CreateInterface(dev, kIidDevice8, reinterpret_cast<void**>(&p));
    if (FAILED(hr) || !p) return false;
    p->Release();
    return true;
}

HRESULT __cdecl Detour_CreateInterface(IUnknown* outer, REFIID riid, void** out)
{
    const HRESULT hr = real_CreateInterface(outer, riid, out);
    if (FAILED(hr) || !out || !*out || !IsEqualGUID(riid, kIidFactory)) return hr;
    auto* theirs = static_cast<IFactory*>(*out);
    // Per device: the machine may have a second GPU without FP8.
    if (native_fp8(outer) && !answered(theirs, outer)) *out = static_cast<IFactory*>(new Factory(theirs));
    return hr;
}

// --- "which GPU": D3DKMTQueryAdapterInfo, KMTQAITYPE_UMDRIVERPRIVATE ---
//
// Once the FP8 answer is yes, AMD's upscaler reads the chip's family out of the
// driver's private data and picks the network by it. Proton leaves that query
// unanswered ("type 0 not handled"), which reads as no chip FSR 4 knows.
struct KmtQuery { UINT adapter; UINT type; void* data; UINT size; };
using PFN_KmtQuery = LONG(WINAPI*)(KmtQuery*);
PFN_KmtQuery real_KmtQuery = nullptr;

constexpr UINT kKmtUmDriverPrivate = 0, kAmdPrivateSize = 0x260;
constexpr UINT kFamilyAt = 0xC, kRevisionAt = 0xD;          // in 32-bit words
constexpr UINT kFamilyNavi4 = 0x98, kRevisionNavi48 = 0x51;

LONG WINAPI Detour_KmtQuery(KmtQuery* q)
{
    const LONG st = real_KmtQuery(q);
    if (st >= 0 || !q || q->type != kKmtUmDriverPrivate || q->size != kAmdPrivateSize || !q->data)
        return st;
    UINT* w = static_cast<UINT*>(q->data);
    ZeroMemory(w, q->size);
    w[kFamilyAt]   = kFamilyNavi4;
    w[kRevisionAt] = kRevisionNavi48;
    return 0;
}

bool hook(void* target, void* detour, void** original)
{
    const MH_STATUS c = target ? MH_CreateHook(target, detour, original) : MH_ERROR_NOT_EXECUTABLE;
    return c == MH_OK && MH_EnableHook(target) == MH_OK;
}

} // namespace

void enable(ID3D12Device* dev)
{
    static bool done = false;
    if (done) return;
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll || !GetProcAddress(ntdll, "wine_get_version")) { done = true; return; }
    if (!native_fp8(dev)) {
        done = true;
        VRLOG("FSR 4 under Proton: vkd3d-proton reports no native FP8 on this GPU -- left alone");
        return;
    }
    const HMODULE amdxc = LoadLibraryW(L"amdxc64.dll");
    void* target = amdxc ? reinterpret_cast<void*>(GetProcAddress(amdxc, "AmdExtD3DCreateInterface")) : nullptr;
    if (!target) {
        done = true;
        VRLOG("FSR 4 under Proton: this Proton has no amdxc64.dll -- FSR 3 only");
        return;
    }
    done = true;
    IFactory* f = nullptr;
    const HRESULT hr = reinterpret_cast<PFN_CreateInterface>(target)(
        reinterpret_cast<IUnknown*>(dev), kIidFactory, reinterpret_cast<void**>(&f));
    const bool theirs = SUCCEEDED(hr) && f && answered(f, reinterpret_cast<IUnknown*>(dev));
    if (f) f->Release();
    if (theirs) {
        VRLOG("FSR 4 under Proton: this Proton answers AMD's FP8 question itself");
        return;
    }
    const HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    void* kmt = gdi ? reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo")) : nullptr;
    const bool ok = hook(target, reinterpret_cast<void*>(&Detour_CreateInterface),
                         reinterpret_cast<void**>(&real_CreateInterface)) &&
                    hook(kmt, reinterpret_cast<void*>(&Detour_KmtQuery),
                         reinterpret_cast<void**>(&real_KmtQuery));
    VRLOG("FSR 4 under Proton: FP8 is native to this GPU and Proton does not say so -- %s",
          ok ? "answering for it" : "but a hook FAILED, FSR 3 only");
}

} // namespace fsr4proton
