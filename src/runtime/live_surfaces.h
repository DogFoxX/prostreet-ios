#pragma once
// Reflection and Shadow Quality changed while the game runs (the in-game menu):
// the game makes those surfaces and textures once, at its start, so they are made
// again here: on the main thread, when it hands RenderThread the next frame
// (sub_8225D5C0) and RenderThread is idle (the frame flag at 82C31FCC is 0).
// Not on RenderThread: the game's heap (sub_82191158, through D3D's
// sub_821938F0) has no lock, and the main thread allocates all the time (0.1.0
// b21 desktop: on RenderThread, a crash in the main thread at the first change).
// Old textures and surfaces are released a second later, when the GPU has long
// finished with them.
//
// The game's render passes (sub_822773D8 adds one, sub_82277478 makes their
// surfaces once): a count at 82C4AB30, then 208-byte descriptors (+0 colour
// surfaces, +4 has depth, +8 width, +12 height, +16 colour formats, +32 depth
// format, +36 MSAA, +40 HiZ). Their surfaces at 82C4AB30+6660, 64 bytes each
// (colour i at +12i: surface, EDRAM tiles, base tile; depth at +48), read by
// sub_82277710 every time a pass begins.

#include <cstdint>
#include <initializer_list>

namespace rt {

// Ask for the Apply functions below at the next frame.
void WantLiveSurfaces();
// Forgets what is pending (a new boot).
void ResetLiveSurfaces();

// For reflections.cpp and shadow.cpp, inside their Apply functions (below).
namespace live {
constexpr uint32_t kNoPass = 0xFFFFFFFF;
// The pass that is open (its resolves not done yet), or kNoPass.
uint32_t OpenPass();
// Makes a pass's surfaces again at this size. False when one couldn't be made
// (then the pass is as it was).
bool RebuildPass(uint32_t pass, uint32_t width, uint32_t height, uint32_t msaa);
// A guest call with arguments past r10 on the stack (the 9th first).
uint64_t Call(uint32_t fn, std::initializer_list<uint64_t> regs, std::initializer_list<uint32_t> stack = {});
// 256 bytes of guest memory for the call's own data, valid until the Apply returns.
uint32_t Scratch();
// D3D Release (a texture or surface), or guest physical memory, a second from now.
void ReleaseLater(uint32_t resource);
void FreeLater(uint32_t address);
}  // namespace live

// Each returns false while it still has something to do (its pass is open).
bool ApplyReflectionQuality();
bool ApplyShadowQuality();

}  // namespace rt
