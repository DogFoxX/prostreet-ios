// Reflection and Shadow Quality while the game runs: see live_surfaces.h.
#include "live_surfaces.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "hd_textures.h"
#include "reflections.h"
#include "rt.h"
#include "shadow.h"

namespace {
constexpr uint32_t kPasses = 0x82C4AB30;            // count, then the descriptors from +4
constexpr uint32_t kPassSurfaces = kPasses + 6660;  // 64 bytes a pass
constexpr uint32_t kOpenPass = kPasses + 8708;
constexpr uint32_t kFrameFlag = 0x82C31FCC;  // RenderThread has a frame (runtime/waits.cpp)
constexpr uint32_t kDescriptorSize = 208, kSurfacesSize = 64;
constexpr uint32_t kEdramTiles = 2048;

constexpr uint32_t kCreateSurface = 0x82874750;  // D3DDevice_CreateSurface(w, h, format, msaa, parameters)
constexpr uint32_t kRelease = 0x82877AF8;        // D3DResource_Release

std::atomic<bool> g_wanted{false}, g_releasing{false};

struct Later {
  std::chrono::steady_clock::time_point due;
  uint32_t what;
  bool memory;  // guest physical memory, not a D3D resource
};
std::mutex g_laterMu;
std::vector<Later> g_later;

uint32_t g_scratch = 0;  // (while the Apply functions run)

// EDRAM tiles of one surface, as sub_82277478 counts them: 80x16 samples a
// tile, rows and columns doubled by MSAA, 64bpp formats twice as many.
uint32_t SurfaceTiles(uint32_t w, uint32_t h, uint32_t format, uint32_t msaa) {
  const uint64_t sw = msaa == 2 ? 2 * w : w, sh = msaa >= 1 ? 2 * h : h;
  const uint64_t cols = (sw + 79) / 80 * 80, rows = (sh + 15) & ~15ull;
  const uint32_t f = format & 63;
  const uint64_t bpp = f == 21 || f == 32 || f == 37 ? 8 : 4;
  return uint32_t(cols * rows * bpp / 5120);
}

void ReleaseDue(bool all) {
  std::vector<Later> due;
  {
    std::lock_guard<std::mutex> l(g_laterMu);
    const auto now = std::chrono::steady_clock::now();
    for (size_t i = 0; i < g_later.size();) {
      if (all || g_later[i].due <= now) {
        due.push_back(g_later[i]);
        g_later.erase(g_later.begin() + i);
      } else {
        ++i;
      }
    }
    g_releasing = !g_later.empty();
  }
  for (const Later& l : due) {
    if (l.memory) rt::Free(l.what);
    else rt::CallGuest(kRelease, {l.what});
  }
}

void Work(PPCContext& ctx) {
  const PPCContext saved = ctx;  // (the pass's own arguments, and all the game expects kept)
  const uint32_t sp = ctx.r1.u32;
  ctx.r1.u32 = (sp - 0x400) & ~0xFu;
  rt::St32(ctx.r1.u32, sp);
  g_scratch = ctx.r1.u32 + 0x200;
  ctx.lr = 0;  // (the overrides that go by their caller see no call site of theirs)
  if (g_wanted.exchange(false)) {
    const bool reflections = rt::ApplyReflectionQuality(), shadows = rt::ApplyShadowQuality();  // (both, each time)
    if (!reflections || !shadows) g_wanted = true;
  }
  if (g_releasing) ReleaseDue(false);
  g_scratch = 0;
  ctx = saved;
}
}  // namespace

void rt::WantLiveSurfaces() { g_wanted = true; }

void rt::ResetLiveSurfaces() {
  g_wanted = false;
  std::lock_guard<std::mutex> l(g_laterMu);
  g_later.clear();  // (the guest memory they were in goes with the session)
  g_releasing = false;
}

uint32_t rt::live::OpenPass() { return rt::Ld32(kOpenPass); }

uint32_t rt::live::Scratch() { return g_scratch; }

uint64_t rt::live::Call(uint32_t fn, std::initializer_list<uint64_t> regs, std::initializer_list<uint32_t> stack) {
  PPCContext& ctx = rt::CurrentContext();
  uint32_t at = ctx.r1.u32 + 0x54;  // the 9th argument's low word, as the game's callers put it
  for (uint32_t v : stack) {
    rt::St32(at - 4, 0);
    rt::St32(at, v);
    at += 8;
  }
  ctx.lr = 0;
  return rt::CallGuest(fn, regs);
}

void rt::live::ReleaseLater(uint32_t resource) {
  if (!resource) return;
  std::lock_guard<std::mutex> l(g_laterMu);
  g_later.push_back({std::chrono::steady_clock::now() + std::chrono::seconds(1), resource, false});
  g_releasing = true;
}

void rt::live::FreeLater(uint32_t address) {
  if (!address) return;
  std::lock_guard<std::mutex> l(g_laterMu);
  g_later.push_back({std::chrono::steady_clock::now() + std::chrono::seconds(1), address, true});
  g_releasing = true;
}

// As sub_82277478 does for each pass: colour surfaces from tile 0 up, the
// depth surface ending where EDRAM does.
bool rt::live::RebuildPass(uint32_t pass, uint32_t width, uint32_t height, uint32_t msaa) {
  if (pass >= rt::Ld32(kPasses)) return false;
  const uint32_t d = kPasses + 4 + pass * kDescriptorSize, s = kPassSurfaces + pass * kSurfacesSize;
  const uint32_t colours = std::min<uint32_t>(rt::Ld32(d), 4);
  const bool depth = rt::Ld8(d + 4) != 0;
  const uint32_t hiZ = rt::Ld8(d + 40) ? 0xFFFFFFFFu : 0;
  const uint32_t params = Scratch();
  struct Made { uint32_t surface, tiles, base; } made[5] = {};
  auto create = [&](uint32_t format, uint32_t base) {
    rt::St32(params, base);
    rt::St32(params + 4, hiZ);
    rt::St32(params + 8, 0);
    return uint32_t(Call(kCreateSurface, {width, height, format, msaa, params}));
  };
  bool ok = true;
  uint32_t base = 0;
  for (uint32_t i = 0; i < colours && ok; i++) {
    const uint32_t format = rt::Ld32(d + 16 + 4 * i), tiles = SurfaceTiles(width, height, format, msaa);
    made[i] = {create(format, base), tiles, base};
    ok = made[i].surface != 0;
    base += tiles;
  }
  if (depth && ok) {
    const uint32_t format = rt::Ld32(d + 32), tiles = SurfaceTiles(width, height, format, msaa);
    made[4] = {create(format, kEdramTiles - tiles), tiles, kEdramTiles - tiles};
    ok = made[4].surface != 0;
  }
  if (!ok) {
    for (const Made& m : made)
      if (m.surface) rt::CallGuest(kRelease, {m.surface});
    return false;
  }
  rt::St32(d + 8, width);
  rt::St32(d + 12, height);
  rt::St32(d + 36, msaa);
  auto put = [&](uint32_t at, const Made& m) {
    ReleaseLater(rt::Ld32(at));
    rt::St32(at, m.surface);
    rt::St32(at + 4, m.tiles);
    rt::St32(at + 8, m.base);
  };
  for (uint32_t i = 0; i < colours; i++) put(s + 12 * i, made[i]);
  if (depth) put(s + 48, made[4]);
  return true;
}

// The main thread hands RenderThread its next frame (sub_8225D4F0 has waited
// for the last one to be done), then makes the frame's commands.
PPC_FUNC_IMPL(__imp__sub_8225D5C0);
PPC_FUNC(sub_8225D5C0) {
  if ((g_wanted.load(std::memory_order_relaxed) || g_releasing.load(std::memory_order_relaxed)) &&
      rt::Atom32(kFrameFlag).load(std::memory_order_acquire) == 0)
    Work(ctx);
  rt::ButtonPromptsFrame();
  __imp__sub_8225D5C0(ctx, base);
}

#ifndef __APPLE__
// Desktop tests: PS_GRAPHICS_THEN="<seconds>:<reflections>,<shadows>;..." changes
// Reflection Quality (percent) and Shadow Quality (percent, 0 off) while the game runs.
static const bool g_fromEnvironment = [] {
  if (const char* e = getenv("PS_GRAPHICS_THEN"); e && strchr(e, ':'))
    std::thread([s = std::string(e)] {
      const auto start = std::chrono::steady_clock::now();
      size_t at = 0;
      while (at < s.size()) {
        const size_t end = std::min(s.find(';', at), s.size());
        const std::string step = s.substr(at, end - at);
        at = end + 1;
        const size_t colon = step.find(':'), comma = step.find(',');
        if (colon == step.npos || comma == step.npos) continue;
        std::this_thread::sleep_until(start + std::chrono::seconds(atoi(step.c_str())));
        rt::ChangeReflectionQuality(uint32_t(atoi(step.c_str() + colon + 1)));
        rt::ChangeShadowQuality(uint32_t(atoi(step.c_str() + comma + 1)));
      }
    }).detach();
  return true;
}();
#endif
