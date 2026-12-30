#pragma once
#include <openxr/openxr.h>

// IDLE PUMP: keeps an OpenXR session alive while nobody is looking through the
// headset, without the game paying for it.
//
// A session in SYNCHRONIZED (headset off the head, asleep, or its stream gone)
// still has to run its frame loop, or the runtime never moves it on to VISIBLE.
// SteamVR under Proton paces that loop at 10 Hz: every xrEndFrame takes 100 ms.
// Run from Present, that is a game at 6 fps on the monitor (measured
// 2026-12-26). So while the headset is idle the loop runs HERE, on a thread of
// its own, with no layers, and the game thread makes no session call at all.
//
// The pump ends by itself on the first session state change. Events it read are
// kept, in order, for the game thread: next_event() hands them out ahead of
// xrPollEvent, so the normal state handling sees everything.
namespace xrpump {

bool start(XrInstance instance, XrSession session);  // no frame may be in flight
bool active();                       // any thread: started and not yet stopped
bool finished();                     // it has ended by itself; call stop()
void stop();                         // ask it to end, wait for it
bool next_event(XrEventDataBuffer& ev);              // after stop(): kept events

} // namespace xrpump
