// The race's view (1280x720 at 4x MSAA) doesn't fit the console's 10 MiB of
// EDRAM, so the game has D3D draw it in strips of 256 rows ("predicated
// tiling"; the front end's 2x view in two of 368): BeginTiling gets the list
// of strips, the game draws the view once, and EndTiling plays the recorded
// commands back for each strip, with only the window offset and scissor
// changed, and resolves each into its part of the same texture. The console
// skips the draws that don't touch a strip, by screen extents its GPU writes
// back. We report every draw as covering the whole screen (EVENT_WRITE_EXT in
// gpu.cpp), so each strip drew the whole view again: in a race, 30-45% of a
// frame's draws were such repeats.
//
// Nothing here has that limit: a render target is a texture of any height. So
// the strips are given to D3D as one, the size of the view. (The game's 1x
// views are already one strip through the same path.) The renderers need to
// know, as they end a target where EDRAM does: gpu::g_wholeView.
#include <cstdlib>

#include "../gpu/gpu.h"
#include "rt.h"

namespace {
// Desktop comparisons: PS_STRIPS=1 keeps the console's strips.
bool KeepStrips() {
  static const bool keep = getenv("PS_STRIPS") != nullptr;
  return keep;
}

// The view the strips make up, when they are what's expected: full width,
// from the top, each starting where the last one ended.
bool WholeView(uint32_t rects, uint32_t count, uint32_t* width, uint32_t* rows, uint32_t* stripRows) {
  if (count < 2 || count > 15 || !rects) return false;
  const uint32_t w = rt::Ld32(rects + 8);
  uint32_t y = 0, tallest = 0;
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t r = rects + i * 16, y0 = rt::Ld32(r + 4), y1 = rt::Ld32(r + 12);
    if (rt::Ld32(r) != 0 || rt::Ld32(r + 8) != w || y0 != y || y1 <= y0) return false;
    tallest = y1 - y0 > tallest ? y1 - y0 : tallest;
    y = y1;
  }
  if (!w || w > 4096 || y > 4096) return false;
  *width = w;
  *rows = y;
  *stripRows = tallest;
  return true;
}

thread_local bool t_whole = false;  // between BeginTiling and EndTiling, as one strip
}  // namespace

// D3DDevice_BeginTiling(device, flags, count, rects, clear colour, z, stencil)
PPC_FUNC_IMPL(__imp__sub_82889340);
PPC_FUNC(sub_82889340) {
  uint32_t w, rows, stripRows;
  t_whole = !KeepStrips() && WholeView(ctx.r6.u32, ctx.r5.u32, &w, &rows, &stripRows);
  if (!t_whole) {
    __imp__sub_82889340(ctx, base);
    return;
  }
  gpu::g_wholeView.store(gpu::WholeView{uint16_t(w), uint16_t(rows), uint16_t(stripRows)});
  static int logged = 0;
  if (logged++ < 3) PS_LOG("rt", "view %ux%u: drawn once instead of in %u strips", w, rows, ctx.r5.u32);
  // The one strip, on the guest stack in a frame of its own.
  const uint32_t sp = ctx.r1.u32, frame = sp - 64, rect = frame + 32;
  rt::St32(frame, sp);
  rt::St32(rect, 0);
  rt::St32(rect + 4, 0);
  rt::St32(rect + 8, w);
  rt::St32(rect + 12, rows);
  ctx.r1.u64 = frame;
  ctx.r5.u64 = 1;
  ctx.r6.u64 = rect;
  __imp__sub_82889340(ctx, base);  // (copies the rectangle)
  ctx.r1.u64 = sp;
}

// D3DDevice_EndTiling(device, flags, resolve rects, texture, ...)
PPC_FUNC_IMPL(__imp__sub_828897C8);
PPC_FUNC(sub_828897C8) {
  if (t_whole) ctx.r5.u64 = 0;  // none given: BeginTiling's own (the game's are the same strips)
  t_whole = false;
  __imp__sub_828897C8(ctx, base);
}
