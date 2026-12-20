#include "reflections.h"

#include <algorithm>
#include <atomic>
#include <utility>
#include <cstdint>

#include "game_speed.h"
#include "live_surfaces.h"
#include "rt.h"

namespace {
constexpr uint32_t kMirrorView = 0x8307A1B0;
constexpr uint32_t kCubeFirstView = 0x8307B250;
constexpr uint32_t kViewStride = 112;
constexpr uint32_t kViewActiveOffset = 12;
constexpr uint32_t kTicksPerSecond = 3600;
constexpr uint32_t kGameFlowState = 0x83092298;
constexpr uint32_t kViewportTable = 0x82B83180;
constexpr uint32_t kViewportStride = 24;

constexpr uint32_t kGameCubeSide = 256, kGameMirrorWidth = 320, kGameMirrorHeight = 240;
constexpr uint32_t kGameMsaa = 2;  // the producers' surfaces: 4x (descriptor +0x24: 0 1x, 1 2x, 2 4x)
constexpr uint32_t kEdramTiles = 2048;

// The producers' passes (sub_8225C0E0 adds them; live_surfaces.h) and textures.
constexpr uint32_t kMirrorPass = 0x82B51ED8, kCubePassA = 0x82B51EDC, kCubePassB = 0x82B51ED0;
constexpr uint32_t kMirrorTexture = 0x82BC3914, kCubeTextureA = 0x82C31F78, kCubeTextureB = 0x82C31F7C;
constexpr uint32_t kCreateTexture = 0x82874630;  // D3DDevice_CreateTexture
constexpr uint32_t kTextureFormat = 0x18280186;  // (the game's, for all three)

std::atomic<uint32_t> g_rate{30};  // updates a second; 0: every frame (Follow FPS Limit)
std::atomic<uint32_t> g_want{0};   // a size asked for while the game runs
std::atomic<bool> g_waiting{false};
uint32_t g_scale = 100;
uint32_t g_cubeSide = kGameCubeSide;
uint32_t g_mirrorWidth = kGameMirrorWidth, g_mirrorHeight = kGameMirrorHeight;
uint32_t g_cubeMsaa = kGameMsaa, g_mirrorMsaa = kGameMsaa;
// The game's own viewport sizes for the producers (slot 5, and 11 to 16), as it set them.
uint32_t g_nativeMirrorW = kGameMirrorWidth, g_nativeMirrorH = kGameMirrorHeight, g_nativeCube = kGameCubeSide;

// EDRAM tiles of one producer pass, as the game sizes it (sub_82277478): a
// 32bpp colour surface and a 32bpp depth surface of the same size. A tile
// holds 80x16 samples; 2x doubles the rows, 4x the rows and columns.
uint32_t PassTiles(uint32_t w, uint32_t h, uint32_t msaa) {
  const uint32_t sw = msaa >= 2 ? w * 2 : w, sh = msaa >= 1 ? h * 2 : h;
  return 2 * ((sw + 79) / 80) * ((sh + 15) / 16);
}

// The game's 4x where the enlarged pass still fits EDRAM, else the most that
// does. Past 2048 tiles the surfaces would wrap onto themselves (the console)
// or be cut short (the Metal renderer caps targets at EDRAM's end).
uint32_t FitMsaa(uint32_t w, uint32_t h) {
  uint32_t msaa = kGameMsaa;
  while (msaa > 0 && PassTiles(w, h, msaa) > kEdramTiles) --msaa;
  return msaa;
}

// Fractional phase in tick*Hz units. Keep only the fractional overshoot
// when rendering: an uneven cadence can reach 30/s at 40 FPS, but a
// long interval never queues more than one refresh.
struct RefreshClock {
  uint64_t ticks = 0, frame = 0;
  uint32_t phase = 0, scene = 0, camera = 0, target = 0;
  bool valid = false;

  bool Due(uint32_t newScene, uint32_t newCamera, uint32_t newTarget) {
    uint64_t now, currentFrame;
    rt::GameTicks(&now, &currentFrame);
    if (!valid || newScene != scene || newCamera != camera || newTarget != target ||
        now < ticks || currentFrame > frame + 1) {
      *this = {now, currentFrame, 0, newScene, newCamera, newTarget, true};
      return true;
    }
    const uint64_t elapsed = now - ticks;
    ticks = now;
    frame = currentFrame;
    if (g_rate.load(std::memory_order_relaxed) == 0) return true;  // (every frame the game draws)
    if (elapsed >= kTicksPerSecond) {
      phase = 0;
      return true;
    }
    const uint32_t credit = phase + uint32_t(elapsed) * g_rate;
    phase = credit % kTicksPerSecond;
    return credit >= kTicksPerSecond;
  }
};
RefreshClock g_cube, g_mirror;

bool Active(uint32_t view) { return *rt::Host(view + kViewActiveOffset) != 0; }

void SetViewport(uint32_t slot, uint32_t width, uint32_t height) {
  const uint32_t descriptor = kViewportTable + slot * kViewportStride;
  rt::St32(descriptor + 16, width);
  rt::St32(descriptor + 20, height);
}
}

void rt::SetReflectionRate(uint32_t updatesPerSecond) {
  switch (updatesPerSecond) {
    case 0: case 15: case 20: case 25: case 30: case 40: case 48: case 60: g_rate = updatesPerSecond; break;
    default: g_rate = 30; break;
  }
}

namespace {
uint32_t ValidScale(uint32_t scalePercent) {
  switch (scalePercent) {
    case 300: case 200: case 100: case 75: case 50: return scalePercent;
    default: return 100;
  }
}

// From the game's own sizes; Render Scale and Fill stay the renderer's.
void UseScale(uint32_t scale) {
  g_scale = scale;
  g_cubeSide = kGameCubeSide * g_scale / 100;
  g_mirrorWidth = kGameMirrorWidth * g_scale / 100;
  g_mirrorHeight = kGameMirrorHeight * g_scale / 100;
  g_cubeMsaa = FitMsaa(g_cubeSide, g_cubeSide);
  g_mirrorMsaa = FitMsaa(g_mirrorWidth, g_mirrorHeight);
  PS_LOG("rt", "reflections %u%%: cube faces %ux%u at %ux MSAA (%u EDRAM tiles), mirror %ux%u at %ux MSAA (%u tiles); %u/s (0: every frame)",
         g_scale, g_cubeSide, g_cubeSide, 1u << g_cubeMsaa, PassTiles(g_cubeSide, g_cubeSide, g_cubeMsaa), g_mirrorWidth,
         g_mirrorHeight, 1u << g_mirrorMsaa, PassTiles(g_mirrorWidth, g_mirrorHeight, g_mirrorMsaa), g_rate.load());
  g_cube = {};
  g_mirror = {};
}
}  // namespace

void rt::SetReflectionSettings(uint32_t scalePercent, uint32_t updatesPerSecond) {
  SetReflectionRate(updatesPerSecond);
  g_want = 0;
  g_waiting = false;
  rt::ResetLiveSurfaces();
  g_nativeMirrorW = kGameMirrorWidth, g_nativeMirrorH = kGameMirrorHeight, g_nativeCube = kGameCubeSide;
  UseScale(ValidScale(scalePercent));
}

bool rt::ReflectionQualityWaiting() { return g_waiting; }

void rt::ChangeReflectionQuality(uint32_t scalePercent) {
  g_want = ValidScale(scalePercent);
  rt::WantLiveSurfaces();
}

// Main thread, between two frames (live_surfaces.cpp): the producers' three
// textures and three passes made again at the new size, as sub_8225C0E0 makes
// them, and their viewports as below.
bool rt::ApplyReflectionQuality() {
  const uint32_t want = g_want.exchange(0);
  if (!want) return true;
  if (want == g_scale) {
    g_waiting = false;
    return true;
  }
  const uint32_t mirrorPass = rt::Ld32(kMirrorPass), cubeA = rt::Ld32(kCubePassA), cubeB = rt::Ld32(kCubePassB);
  if (const uint32_t open = live::OpenPass(); open == mirrorPass || open == cubeA || open == cubeB) {
    uint32_t none = 0;
    g_want.compare_exchange_strong(none, want);  // (unless another was asked for since)
    return false;
  }
  const uint32_t old = g_scale;
  UseScale(want);
  auto texture = [](uint32_t w, uint32_t h, uint32_t faces, uint32_t type) {
    return uint32_t(live::Call(kCreateTexture, {w, h, faces, 1, 0, kTextureFormat, 0, type}));
  };
  const uint32_t mirror = texture(g_mirrorWidth, g_mirrorHeight, 1, 3);
  const uint32_t cubeTexA = texture(g_cubeSide, g_cubeSide, 6, 18), cubeTexB = texture(g_cubeSide, g_cubeSide, 6, 18);
  if (!mirror || !cubeTexA || !cubeTexB) {
    for (uint32_t t : {mirror, cubeTexA, cubeTexB}) live::ReleaseLater(t);
    PS_LOG("rt", "reflections: no memory for %u%%, kept %u%%", want, old);
    UseScale(old);
    g_waiting = true;
    return true;
  }
  g_waiting = false;
  bool ok = live::RebuildPass(mirrorPass, g_mirrorWidth, g_mirrorHeight, g_mirrorMsaa);
  ok &= live::RebuildPass(cubeA, g_cubeSide, g_cubeSide, g_cubeMsaa);
  ok &= live::RebuildPass(cubeB, g_cubeSide, g_cubeSide, g_cubeMsaa);
  if (!ok) PS_LOG("rt", "reflections: a pass's surfaces could not be made again");
  const std::pair<uint32_t, uint32_t> swaps[] = {{kMirrorTexture, mirror}, {kCubeTextureA, cubeTexA}, {kCubeTextureB, cubeTexB}};
  for (const auto& [at, made] : swaps) {
    live::ReleaseLater(rt::Ld32(at));
    rt::St32(at, made);
  }
  const bool larger = g_scale > 100;
  SetViewport(5, larger ? g_mirrorWidth : g_nativeMirrorW, larger ? g_mirrorHeight : g_nativeMirrorH);
  for (uint32_t slot = 11; slot <= 16; ++slot) SetViewport(slot, larger ? g_cubeSide : g_nativeCube, larger ? g_cubeSide : g_nativeCube);
  PS_LOG("rt", "reflections: now %u%% while the game runs (was %u%%)", g_scale, old);
  return true;
}

// The cube producer's per-screen setup runs even on a skipped refresh.
// Only gate the normal six-face batch; leave partial face sets and the
// game's split-screen path alone.
bool PsSkipCubeRefresh(PPCRegister& stack) {
  if (rt::Ld32(stack.u32 + 0x58)) {
    g_cube.valid = false;
    return false;
  }
  for (unsigned i = 0; i < 6; ++i) {
    if (!Active(kCubeFirstView + i * kViewStride)) {
      g_cube.valid = false;
      return false;
    }
  }
  // Match the resolve and sampler's selection of the two guest cube textures.
  const uint32_t target = rt::Ld32(rt::Ld32(0x82BC3B3C) ? 0x82C31F7C : 0x82C31F78);
  return !g_cube.Due(rt::Ld32(kGameFlowState), rt::Ld32(0x8307A114), target);
}

PPC_FUNC_IMPL(__imp__sub_822656F0);
PPC_FUNC(sub_822656F0) {
  if (ctx.r4.u8 || !Active(kMirrorView)) {
    g_mirror.valid = false;
  } else if (!g_mirror.Due(rt::Ld32(kGameFlowState), rt::Ld32(kMirrorView + 0x44), rt::Ld32(0x82BC3914))) {
    return;
  }
  __imp__sub_822656F0(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_8225C0E0);
PPC_FUNC(sub_8225C0E0) {
  g_cube.valid = g_mirror.valid = false;
  __imp__sub_8225C0E0(ctx, base);
}

// Filter by producer call site, not by size. Other 256x256 textures and
// the main, picture-in-picture, shadow and post-process targets are unrelated.
PPC_FUNC_IMPL(__imp__sub_82874630);
PPC_FUNC(sub_82874630) {
  if (g_scale != 100) switch (ctx.lr) {
    case 0x8225C190: ctx.r3.u64 = g_mirrorWidth; ctx.r4.u64 = g_mirrorHeight; break;
    case 0x8225C264: case 0x8225C290: ctx.r3.u64 = ctx.r4.u64 = g_cubeSide; break;
  }
  __imp__sub_82874630(ctx, base);
}

// The producers' render surfaces (colour and depth, one EDRAM pass each). Native
// sizes go through untouched: Medium is the game's own path.
PPC_FUNC_IMPL(__imp__sub_822773D8);
PPC_FUNC(sub_822773D8) {
  const uint32_t descriptor = ctx.r5.u32;
  if (g_scale != 100) {
    switch (ctx.lr) {
      case 0x8225C33C:
        rt::St32(descriptor + 8, g_mirrorWidth);
        rt::St32(descriptor + 12, g_mirrorHeight);
        rt::St32(descriptor + 0x24, g_mirrorMsaa);
        break;
      case 0x8225C388: case 0x8225C3CC:
        rt::St32(descriptor + 8, g_cubeSide);
        rt::St32(descriptor + 12, g_cubeSide);
        rt::St32(descriptor + 0x24, g_cubeMsaa);
        break;
    }
  }
  __imp__sub_822773D8(ctx, base);
}

// The producers' entries in the game's viewport table (slot 5, the mirror;
// 11-16, the cube faces). The GPU viewport and scissor follow them, capped at
// the render surface; the game's view setup also reads them on the CPU
// (sub_821DEB00 and others, through the per-view table at 82C3E4C0 +0x210) and
// chooses what to draw from them. So:
// - larger presets (High, Ultra) enlarge them, or only a native-sized corner of
//   the larger surface is drawn (b37 desktop: 256x256 of each 512x512 face);
// - smaller presets (Low, Very Low) leave them at the game's sizes: shrunk, the
//   road and ground were left out of every cube face at 192 and 128 (0.0.8
//   b33-b36 too). Kept native, the viewport is capped at the smaller surface and
//   the game's own scene is drawn into fewer pixels.
void PsReflectionViewportSizes() {
  const uint32_t mirror = kViewportTable + 5 * kViewportStride, cube = kViewportTable + 11 * kViewportStride;
  g_nativeMirrorW = rt::Ld32(mirror + 16), g_nativeMirrorH = rt::Ld32(mirror + 20), g_nativeCube = rt::Ld32(cube + 16);
  if (g_scale <= 100) return;
  SetViewport(5, g_mirrorWidth, g_mirrorHeight);
  for (uint32_t slot = 11; slot <= 16; ++slot) SetViewport(slot, g_cubeSide, g_cubeSide);
}
