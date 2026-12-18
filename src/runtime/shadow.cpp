// Shadow Quality. The game draws one shadow map a frame, the world's and the
// cars' shadows together (view 27; 28 for the second screen): a 1600x1600
// depth surface at 1x, resolved into one of two textures. Its other shadow
// surfaces (the cars' own maps, views 29-30) belong to functions nothing calls.
//
// EDRAM: 1600x1600 takes 2000 of the 2048 tiles, so the game's own size is the
// largest the console could draw in one go. Larger ones keep the game's place in
// EDRAM and the renderers let them run past its end (gpu::g_largeShadow).
#include "shadow.h"

#include <atomic>
#include <cstring>

#include "../gpu/gpu.h"
#include "live_surfaces.h"
#include "rt.h"

namespace {
constexpr uint32_t kGameSize = 1600;
constexpr uint32_t kGameBaseTile = 48;  // the game puts its map at the end of EDRAM: 2048 - 2000
constexpr uint32_t kViewportTable = 0x82B83180;
constexpr uint32_t kViewportStride = 24;
// The map's three passes (sub_8226FB40 adds them; live_surfaces.h) and two textures.
constexpr uint32_t kShadowPasses[] = {0x82B52180, 0x82B52184, 0x83071C48};
constexpr uint32_t kShadowTextures = 0x82BC3AFC;  // two pointers
constexpr uint32_t kDepthFormat = 0x2D200196;     // (the game's, for the textures too)
constexpr uint32_t kSetTextureHeader = 0x82A1B9F8, kPhysicalAlloc = 0x82A86318, kOffsetAddress = 0x82A1C138;
std::atomic<uint32_t> g_shadowSize{kGameSize};
std::atomic<bool> g_off{false};
std::atomic<int32_t> g_want{-1};  // a Shadow Quality asked for while the game runs
std::atomic<bool> g_waiting{false};

uint32_t SizeFor(uint32_t percent, bool* off) {
  *off = percent == 0;
  if (*off) percent = 50;  // (still cleared and resolved every frame: the small one)
  if (percent != 200 && percent != 150 && percent != 75 && percent != 50) percent = 100;
  return kGameSize * percent / 100;
}

void UseSize(uint32_t size) {
  g_shadowSize = size;
  gpu::WholeView large{};
  if (size > kGameSize) {
    const uint32_t tilesPerRow = (size + 79) / 80;
    large.pitch = large.rows = uint16_t(size);
    large.stripRows = uint16_t((2048 - kGameBaseTile) / tilesPerRow * 16);
  }
  gpu::g_largeShadow.store(large);
}
}  // namespace

void rt::SetShadowQuality(uint32_t percent) {
  bool off;
  const uint32_t size = SizeFor(percent, &off);
  g_off = off;
  g_want = -1;
  g_waiting = false;
  UseSize(size);
  PS_LOG("rt", "shadows: %s%ux%u", off ? "off, map " : "", size, size);
}

bool rt::ShadowQualityWaiting() { return g_waiting; }

void rt::ChangeShadowQuality(uint32_t percent) {
  bool off;
  SizeFor(percent, &off);
  g_off = off;  // (read at every draw list)
  g_want = int32_t(percent);
  rt::WantLiveSurfaces();
}

// Main thread, between two frames (live_surfaces.cpp): the map's two textures
// and three passes made again at the new size, as sub_8226FB40 makes them.
bool rt::ApplyShadowQuality() {
  const int32_t want = g_want.exchange(-1);
  if (want < 0) return true;
  bool off;
  const uint32_t size = SizeFor(uint32_t(want), &off), old = g_shadowSize;
  if (size == old) {
    g_waiting = false;
    PS_LOG("rt", "shadows: %s%ux%u while the game runs", off ? "off, map " : "", size, size);
    return true;
  }
  const uint32_t open = live::OpenPass();
  for (uint32_t at : kShadowPasses)
    if (rt::Ld32(at) == open) {
      int32_t none = -1;
      g_want.compare_exchange_strong(none, want);  // (unless another was asked for since)
      return false;
    }
  // The textures' headers made in scratch first, so nothing changes without the
  // memory. (Always made afresh: sub_82A1C138 adds the address to the header's.)
  const uint32_t headers[2] = {live::Scratch() + 64, live::Scratch() + 128};
  auto header = [&](uint32_t at, uint32_t n) {
    std::memset(rt::Host(at), 0, 52);
    return uint32_t(live::Call(kSetTextureHeader, {n, n, 1, 0, kDepthFormat, 0, 0, 0}, {0xFFFFFFFFu, 0, at, 0, 0}));
  };
  const uint32_t bytes = header(headers[0], size), oldBytes = header(live::Scratch() + 192, old);
  uint32_t memory[2] = {}, was[2], wasBytes[2];
  for (int i = 0; i < 2; i++) {
    // The old one's memory, from XPhysicalAlloc (MmAllocatePhysicalMemoryEx: the physical heap at A0000000).
    was[i] = 0xA0000000u | (rt::Ld32(rt::Ld32(kShadowTextures + 4 * i) + 32) & 0x1FFFF000u);
    wasBytes[i] = rt::AllocationSize(was[i]) == ((oldBytes + 0xFFF) & ~0xFFFu) ? oldBytes : 0;  // (its own block)
  }
  auto allocate = [&](uint32_t n) {
    for (int i = 0; i < 2; i++) {
      memory[i] = uint32_t(live::Call(kPhysicalAlloc, {n, 0xFFFFFFFFu, 0, 1028}));
      if (!memory[i]) {
        if (i) rt::Free(memory[0]);
        memory[0] = 0;
        return false;
      }
    }
    return true;
  };
  bool freed = false;
  if (!allocate(bytes) && wasBytes[0] && wasBytes[1]) {
    // No room beside the old maps (the game keeps little of its 512 MiB free in
    // a race): they go first. The renderers' last use of them is long done but
    // for this frame's, which only ever draws into the map.
    for (uint32_t w : was) rt::Free(w);
    freed = true;
    if (!allocate(bytes)) {
      if (!allocate(oldBytes)) {
        // (they'd draw into memory that isn't theirs: off until a size fits)
        g_off = true;
        PS_LOG("rt", "shadows: no memory for %ux%u, nor for the old map again: off", size, size);
        return true;
      }
      for (int i = 0; i < 2; i++) {
        header(headers[i], old);
        live::Call(kOffsetAddress, {headers[i], memory[i]});
        std::memcpy(rt::Host(rt::Ld32(kShadowTextures + 4 * i) + 20), rt::Host(headers[i] + 20), 32);
      }
      PS_LOG("rt", "shadows: no memory for %ux%u (%u bytes each), kept %ux%u", size, size, bytes, old, old);
      g_waiting = true;
      return true;
    }
  }
  if (!memory[0]) {
    PS_LOG("rt", "shadows: no memory for %ux%u (%u bytes each), kept %ux%u", size, size, bytes, old, old);
    g_waiting = true;
    return true;
  }
  g_waiting = false;
  header(headers[1], size);
  UseSize(size);  // (before the surfaces: sub_82874750 below goes by it)
  bool ok = true;
  for (uint32_t at : kShadowPasses) ok &= live::RebuildPass(rt::Ld32(at), size, size, 0);
  if (!ok) PS_LOG("rt", "shadows: a pass's surfaces could not be made again");
  for (int i = 0; i < 2; i++) {
    live::Call(kOffsetAddress, {headers[i], memory[i]});
    const uint32_t texture = rt::Ld32(kShadowTextures + 4 * i);
    std::memcpy(rt::Host(texture + 20), rt::Host(headers[i] + 20), 32);  // flush ranges and fetch constant
    if (freed) continue;
    if (wasBytes[i]) live::FreeLater(was[i]);
    else PS_LOG("rt", "shadows: the old map at %08X isn't the start of an allocation, not freed", was[i]);
  }
  for (uint32_t slot : {7u, 8u, 9u, 10u}) {
    const uint32_t descriptor = kViewportTable + slot * kViewportStride;
    rt::St32(descriptor + 16, size);
    rt::St32(descriptor + 20, size);
  }
  PS_LOG("rt", "shadows: %s%ux%u while the game runs (was %ux%u)", off ? "off, map " : "", size, size, old, old);
  return true;
}

void rt::SetShadowResolution(uint32_t percent, double) { SetShadowQuality(percent); }

// TU2 eShadowMapInitPlat: three shadow surfaces and two sampled textures.
void PsShadowSurfaceSize(PPCRegister& size) {
  size.u64 = g_shadowSize;
}

void PsShadowTextureSize(PPCRegister& width, PPCRegister& height) {
  width.u64 = height.u64 = g_shadowSize;
}

// TU2 shadow projection's two-texel offset in normalized texture coordinates.
void PsShadowTexelOffset(PPCRegister& offset) {
  if (const uint32_t size = g_shadowSize; size != kGameSize) offset.f64 = double(2.0f / float(size));
}

PPC_FUNC_IMPL(__imp__sub_8225C3E0);
PPC_FUNC(sub_8225C3E0) {
  __imp__sub_8225C3E0(ctx, base);
  const uint32_t size = g_shadowSize;
  if (size == kGameSize) return;
  // Only the four descriptors for EVIEW_SHADOWMAP1/2 and
  // EVIEW_SHADOWMAPCAR1/2; the main camera and speed-effect depth are separate.
  for (uint32_t slot : {7u, 8u, 9u, 10u}) {
    const uint32_t descriptor = kViewportTable + slot * kViewportStride;
    rt::St32(descriptor + 16, size);
    rt::St32(descriptor + 20, size);
  }
}

// D3DDevice_CreateSurface(width, height, format, msaa, parameters: the base
// tile first). The game has its depth surfaces end where EDRAM does, so one
// larger than EDRAM would start before its beginning.
PPC_FUNC_IMPL(__imp__sub_82874750);
PPC_FUNC(sub_82874750) {
  if (const uint32_t size = g_shadowSize; size > kGameSize && ctx.r3.u32 == size && ctx.r4.u32 == size && ctx.r7.u32 &&
      int32_t(rt::Ld32(ctx.r7.u32)) < 0)
    rt::St32(ctx.r7.u32, kGameBaseTile);
  __imp__sub_82874750(ctx, base);
}

// Draws one of a view's draw lists (r3 the render command, +0x18 the list's
// name). Off: the shadow map's three are left out, and the scenery's shadow mesh
// (below). The pass around them still clears the map and resolves it, and a
// clear map shades nothing. (The soft
// dark patch under a car is CarAmbientShadow, another list: it stays.)
PPC_FUNC_IMPL(__imp__sub_82261C90);
PPC_FUNC(sub_82261C90) {
  if (g_off) {
    const uint32_t name = rt::Ld32(ctx.r3.u32 + 0x18);
    if (name == 0x82083E24 ||  // "carShadows"
        name == 0x82083EBC ||  // "worldShadows"
        name == 0x82083ECC) {  // "worldModelsShadow"
      // Emptied, as drawing it does (sub_8227A360): the lists are used again.
      if (const uint32_t list = rt::Ld32(ctx.r3.u32 + 0xC)) {
        rt::St32(list, 0);
        rt::St32(list + 4, 0);
      }
      return;
    }
  }
  __imp__sub_82261C90(ctx, base);
}

// Draws the scenery's shadow mesh ("eShadowMapMesh") into the shadow map; its
// three callers are all that pass.
PPC_FUNC_IMPL(__imp__sub_822713E8);
PPC_FUNC(sub_822713E8) {
  if (g_off) return;
  __imp__sub_822713E8(ctx, base);
}
