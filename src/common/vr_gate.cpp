#include "common/vr_gate.h"
#include "common/log.h"

#include <windows.h>
#include <d3d11.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace vrgate {
namespace {

enum : int { kUnknown = 0, kOn = 1, kOff = 2 };

// Long enough for a runtime that has to wake its service, short enough that a
// hung runtime does not hold the game's window hostage for long.
constexpr DWORD kProbeTimeoutMs = 10000;
// Under Proton the first contact with SteamVR alone was measured at 6.4 s, and
// the headset check comes on top.
constexpr DWORD kProbeTimeoutWineMs = 25000;
std::atomic<DWORD> g_probeTid{0};

std::atomic<int>  g_state{kUnknown};
std::atomic<bool> g_passthrough{false};
HANDLE            g_done = nullptr;      // manual-reset; set when the probe has answered
char              g_why[200] = "";       // written once, by whoever decides "off"

void decide(int verdict, const char* why)
{
    int expected = kUnknown;
    if (g_state.compare_exchange_strong(expected, verdict) && verdict == kOff)
        strcpy_s(g_why, why);
}

bool under_wine()
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}

// SteamVR under Proton says "headset present" for one that is asleep, off the
// head, or whose Steam Link stream ended an hour ago. The only honest answer is
// a session's: it reaches VISIBLE when the headset is showing it and stays in
// SYNCHRONIZED when it is not. So run an empty one, on a device of the probe's
// own, and see. Anything unexpected on the way means "could not tell", which
// counts as showing: VR stays on, as it was before this check existed.
bool headset_showing(XrInstance inst, XrSystemId sys, char (&why)[200])
{
    constexpr ULONGLONG kReadyMs = 5000, kVisibleMs = 5000;

    PFN_xrGetD3D11GraphicsRequirementsKHR getReq = nullptr;
    XrGraphicsRequirementsD3D11KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    if (XR_FAILED(xrGetInstanceProcAddr(inst, "xrGetD3D11GraphicsRequirementsKHR",
                                        (PFN_xrVoidFunction*)&getReq)) ||
        XR_FAILED(getReq(inst, sys, &req)))
        return true;

    HMODULE d3d = LoadLibraryW(L"d3d11.dll");
    auto create = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(
                            GetProcAddress(d3d, "D3D11CreateDevice")) : nullptr;
    ID3D11Device* dev = nullptr;
    if (!create || FAILED(create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &dev, nullptr, nullptr))) {
        VRLOG("VR gate: no D3D11 device for the headset check -- skipped");
        return true;
    }
    XrGraphicsBindingD3D11KHR bind{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
    bind.device = dev;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &bind;
    sci.systemId = sys;
    XrSession ses = XR_NULL_HANDLE;
    XrResult r = xrCreateSession(inst, &sci, &ses);
    if (XR_FAILED(r)) {
        VRLOG("VR gate: xrCreateSession -> %d in the headset check -- skipped", (int)r);
        dev->Release();
        return true;
    }

    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false, showing = false;
    ULONGLONG since = GetTickCount64();
    while (!showing) {
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(inst, &ev) == XR_SUCCESS) {
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                state = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev)->state;
                if (state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                    bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    running = XR_SUCCEEDED(xrBeginSession(ses, &bi));
                    since = GetTickCount64();
                }
                showing |= state == XR_SESSION_STATE_VISIBLE || state == XR_SESSION_STATE_FOCUSED;
            }
            ev = {XR_TYPE_EVENT_DATA_BUFFER};
        }
        if (showing || GetTickCount64() - since > (running ? kVisibleMs : kReadyMs)) break;
        if (!running) { Sleep(10); continue; }
        XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState fs{XR_TYPE_FRAME_STATE};
        XrFrameBeginInfo fb{XR_TYPE_FRAME_BEGIN_INFO};
        XrFrameEndInfo fe{XR_TYPE_FRAME_END_INFO};
        fe.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        if (XR_FAILED(xrWaitFrame(ses, &wi, &fs)) || XR_FAILED(xrBeginFrame(ses, &fb))) {
            Sleep(10);
            continue;
        }
        fe.displayTime = fs.predictedDisplayTime;
        xrEndFrame(ses, &fe);
    }
    xrDestroySession(ses);
    dev->Release();
    if (!showing)
        sprintf_s(why, "headset is not being worn or not connected (session state %d)", (int)state);
    return showing;
}

DWORD WINAPI probe_thread(void*)
{
    g_probeTid.store(GetCurrentThreadId());
    const ULONGLONG t0 = GetTickCount64();
    char why[200] = "";
    int verdict = kOff;

    // Exactly the instance the mod itself asks for (xr::ensure_instance): 1.0,
    // because 1.0-only runtimes reject a 1.1 request, and D3D11 because nothing
    // works without it.
    const char* exts[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    ici.enabledExtensionCount = 1;
    ici.enabledExtensionNames = exts;
    strcpy_s(ici.applicationInfo.applicationName, "SnowRunnerVR probe");
    ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);

    XrInstance inst = XR_NULL_HANDLE;
    XrResult r = xrCreateInstance(&ici, &inst);
    if (XR_FAILED(r)) {
        sprintf_s(why, "no usable OpenXR runtime (xrCreateInstance -> %d)", (int)r);
    } else {
        XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
        sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        XrSystemId sys = XR_NULL_SYSTEM_ID;
        r = xrGetSystem(inst, &sgi, &sys);
        if (XR_SUCCEEDED(r)) {
            // SRVR_FORCE_VR=1 (Steam launch options) skips the check below.
            const bool forced = GetEnvironmentVariableW(L"SRVR_FORCE_VR", nullptr, 0) != 0;
            if (!under_wine() || forced || headset_showing(inst, sys, why))
                verdict = kOn;
        } else
            sprintf_s(why, "OpenXR runtime present but no headset (xrGetSystem -> %d)", (int)r);
        // Gone before anything else can ask for an instance: the mod creates
        // its own later, and only after vr_on() has seen this answer.
        xrDestroyInstance(inst);
    }

    const unsigned ms = (unsigned)(GetTickCount64() - t0);
    if (verdict == kOn)
        VRLOG("VR gate: OpenXR runtime and headset found in %u ms -- VR on", ms);
    else
        VRLOG("VR gate: %s, after %u ms", why, ms);
    decide(verdict, why);
    SetEvent(g_done);
    return 0;
}

void go_passthrough()
{
    bool expected = false;
    if (!g_passthrough.compare_exchange_strong(expected, true)) return;
    // The hooks already in place STAY in place and pass every call straight
    // through (each detour checks off()). They are NOT disabled: MinHook's
    // disable writes back the bytes it saw before its own patch, which wipes
    // any hook another component put on the same function afterwards -- Steam
    // Input's XInput hooks among them, which is the whole pad when a
    // controller goes through Steam.
    VRLOG("VR OFF -- %s. Hooks pass everything through and no more will be "
          "installed: the game runs as it would without the mod.", g_why);
}

} // namespace

void start_probe()
{
    g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE t = g_done ? CreateThread(nullptr, 0, &probe_thread, nullptr, 0, nullptr) : nullptr;
    if (t) {
        CloseHandle(t);
        return;
    }
    // No probe possible: behave as the mod always did.
    VRLOG("VR gate: could not start the OpenXR probe (err %lu) -- VR assumed on", GetLastError());
    decide(kOn, "");
    if (g_done) SetEvent(g_done);
}

bool off()
{
    return g_state.load(std::memory_order_relaxed) == kOff;
}

bool vr_on()
{
    int s = g_state.load();
    if (s == kUnknown) {
        // The probe's own D3D11 device comes through this DLL's factory exports:
        // it must neither wait for itself nor be hooked.
        if (GetCurrentThreadId() == g_probeTid.load()) return false;
        const DWORD limit = under_wine() ? kProbeTimeoutWineMs : kProbeTimeoutMs;
        const DWORD w = g_done ? WaitForSingleObject(g_done, limit) : WAIT_FAILED;
        if (w != WAIT_OBJECT_0) {
            char why[200];
            sprintf_s(why, "OpenXR probe gave no answer within %lu ms", limit);
            decide(kOff, why);
        }
        s = g_state.load();
    }
    if (s == kOff) {
        go_passthrough();
        return false;
    }
    return true;
}

} // namespace vrgate
