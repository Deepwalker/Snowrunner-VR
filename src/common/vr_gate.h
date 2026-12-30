#pragma once

// VR GATE: is there an OpenXR runtime AND a headset? If not, the mod gets out
// of the way completely and the game runs exactly as it would without it --
// dxgi.dll then only forwards to the real one.
//
// The answer comes from a probe that does what xr::ensure_instance() does
// (OpenXR 1.0 instance with XR_KHR_D3D11_enable, then an HMD system) on its own
// thread, started from DllMain. DllMain cannot wait for it (the probe needs the
// loader lock to load the runtime), so the first place that is about to change
// the game -- the main window's class or the window itself, the first DXGI
// factory, DirectInput, the mod's own XR instance -- asks vr_on(), which waits
// for the probe the first time (at most kProbeTimeoutMs). A "no" there stops the
// rest from being installed, and every hook already in place passes straight
// through (off()). They are deliberately not disabled -- see go_passthrough().
namespace vrgate {

// DllMain-safe: only creates the probe thread.
void start_probe();

// True if VR is on. The first call before the probe has answered blocks until
// it does (or times out, which counts as "no"). Call only from game code paths
// that cannot be holding the loader lock.
bool vr_on();

// Non-blocking: true once the probe has said "no VR". For detours that must
// never wait (input polling, monitor queries): they pass through when true.
bool off();

} // namespace vrgate
