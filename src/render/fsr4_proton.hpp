#pragma once

struct ID3D12Device;

// FSR 4 UNDER PROTON, on a Radeon that runs it natively (RDNA 4).
//
// AMD's upscaler asks the driver -- amdxc64.dll, AmdExtD3DCreateInterface --
// whether the GPU multiplies FP8 matrices, and offers FSR 4 only on a yes.
// Proton's own amdxc64.dll (Experimental 11.0, December 2026) does not know the
// question (IAmdExtD3DDevice8, "unknown guid {f714e11a-...}"), so an RX 9070 XT
// was offered FSR 3 alone; with Proton's FSR4_UPGRADE=1 the upscaler names itself
// 4.1.1 and still runs FSR 3's shaders. Known: ValveSoftware/Proton issue 9908.
// The second question, which chip it is (D3DKMTQueryAdapterInfo), goes unanswered
// as well.
//
// Everything under the question works: vkd3d-proton translates those shaders and
// Mesa runs them. So the mod answers both -- for its own FSR, in this process, and
// only where vkd3d-proton itself says FP8 is native to the GPU. A Proton that
// answers by itself (GE, or a later Experimental) is left to do so. Windows is
// never touched.
//
// The interfaces are AMD's; their layout under Wine was worked out by Etaash
// Mathamsetty for wine's amdxc64 (GE-Proton's amdxc patches).
namespace fsr4proton {

// Before AMD's loader looks at the device. Harmless to repeat. True when the
// answer is in place, or was not needed.
void enable(ID3D12Device* dev);

} // namespace fsr4proton
