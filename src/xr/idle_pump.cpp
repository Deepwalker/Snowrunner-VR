#include "xr/idle_pump.h"
#include "common/log.h"

#include <windows.h>
#include <atomic>
#include <deque>

namespace xrpump {
namespace {

// xrEndFrame holds the game's D3D11 queue for as long as SteamVR makes it wait,
// up to 100 ms, whichever thread calls it: every idle frame is one hitch on the
// monitor. So they are rare. The price is up to this long before the picture is
// back in a headset that has just been put on.
constexpr ULONGLONG kFrameGapMs = 3000;

XrInstance        g_instance = XR_NULL_HANDLE;
XrSession         g_session  = XR_NULL_HANDLE;
HANDLE            g_thread   = nullptr;
std::atomic<bool> g_active{false}, g_quit{false}, g_finished{false};
std::deque<XrEventDataBuffer> g_events;   // worker's until it ends, then the game thread's

// True if a session state change was among them.
bool drain_events()
{
    bool change = false;
    for (;;) {
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        if (xrPollEvent(g_instance, &ev) != XR_SUCCESS) return change;
        g_events.push_back(ev);
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED ||
            ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
            change = true;
    }
}

bool empty_frame()
{
    XrFrameWaitInfo  wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState     fs{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(g_session, &wi, &fs))) return false;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(g_session, &bi))) return false;
    XrFrameEndInfo   ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    return XR_SUCCEEDED(xrEndFrame(g_session, &ei));
}

DWORD WINAPI pump_thread(void*)
{
    ULONGLONG last = GetTickCount64();
    while (!g_quit.load()) {
        if (drain_events()) break;
        if (GetTickCount64() - last >= kFrameGapMs) {
            empty_frame();
            last = GetTickCount64();
        }
        Sleep(50);
    }
    g_finished.store(true);
    return 0;
}

} // namespace

bool start(XrInstance instance, XrSession session)
{
    if (g_active.load()) return true;
    g_instance = instance;
    g_session  = session;
    g_quit.store(false);
    g_finished.store(false);
    g_thread = CreateThread(nullptr, 0, pump_thread, nullptr, 0, nullptr);
    if (!g_thread) return false;
    g_active.store(true);
    return true;
}

bool active()   { return g_active.load(std::memory_order_relaxed); }
bool finished() { return g_finished.load(); }

void stop()
{
    if (!g_active.load()) return;
    g_quit.store(true);
    WaitForSingleObject(g_thread, INFINITE);
    CloseHandle(g_thread);
    g_thread = nullptr;
    g_active.store(false);
}

bool next_event(XrEventDataBuffer& ev)
{
    if (g_active.load() || g_events.empty()) return false;
    ev = g_events.front();
    g_events.pop_front();
    return true;
}

} // namespace xrpump
