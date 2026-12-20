// The game's own debug print (a printf the retail game leaves switched off):
// its messages go to log.txt, so a crash the game raises itself (EA's fatal
// errors write to address 0 right after printing why, e.g. "ERROR:
// AllocationHeader->Magic is clobbered") says what it was.
#include <atomic>
#include <cstring>
#include <string>

#include "rt.h"

namespace rt {
std::string FormatGuestPrintf(PPCContext& ctx, uint32_t fmt, int firstArg);  // kernel.cpp
}

namespace {
std::atomic<uint32_t> g_prints{0};

// The heap check found a block whose header was written over (tag byte at +9
// not 0x22), and the game is about to stop. What was written, and the live
// block just below it (the likeliest to have run over its end), tell who did
// it: the crash itself comes long after. Header: +0 next, +4 previous,
// +8 pool, +9 tag, +A offset to the memory, +C size, +10 size asked for.
void LogHeapNeighbours(uint32_t bad, uint32_t before) {
  auto physical = [](uint32_t a) { return a >= 0xA0000000u && a < 0xFFFFF000u && !(a & 3); };  // (always mapped)
  if (!physical(bad)) return;
  auto dump = [](const char* what, uint32_t a, int lines) {
    for (int i = 0; i < lines; i++, a += 16)
      PS_LOG("heap", "%s %08X: %08X %08X %08X %08X", what, a, rt::Ld32(a), rt::Ld32(a + 4), rt::Ld32(a + 8), rt::Ld32(a + 12));
  };
  dump("around", (bad & ~0xFu) - 0x40, 12);
  // The list both ways from the damage: back from the block before it, on from
  // its own link if that survived. Ends at the pool's list head (not physical).
  uint32_t below = 0, blocks = 0;
  auto walk = [&](uint32_t at, uint32_t link) {
    for (uint32_t n = 0; physical(at) && at != bad && n < 100000; n++, at = rt::Ld32(at + link)) {
      blocks++;
      if (at < bad && at > below) below = at;
    }
  };
  walk(before, 4);
  walk(rt::Ld32(bad), 0);
  PS_LOG("heap", "%u live blocks seen; just below the damage: %08X, size %X (asked %X), ends %08X", blocks, below,
         below ? rt::Ld32(below + 0xC) : 0, below ? rt::Ld32(below + 0x10) : 0, below ? below + rt::Ld32(below + 0xC) : 0);
  if (below) dump("below", below, 6);
  if (physical(before)) dump("listed before", before, 4);
}

void GamePrint(PPCContext& ctx) {
  uint32_t fmt = ctx.r3.u32;
  ctx.r3.u64 = 0;
  if (!fmt) return;
  // Log Level Normal: only errors; Debug: every message. (A message not logged costs
  // no formatting.) The desktop host, Debug without traces: the first 300, then errors.
  const char* f = (const char*)rt::Host(fmt);
  bool error = strstr(f, "ERROR") || strstr(f, "rror") || strstr(f, "ASSERT") || strstr(f, "FATAL");
  if (!error && !ps::LogTraces()) {
    if (!ps::LogDebug()) return;
    uint32_t n = ++g_prints;
    if (n > 300) {
      if (n == 301) PS_LOG("game", "print: (from here on only errors)");
      return;
    }
  }
  const bool clobbered = strstr(f, "AllocationHeader->Magic is clobbered") != nullptr;
  const uint32_t bad = ctx.r4.u32, before = ctx.r5.u32;
  std::string s = rt::FormatGuestPrintf(ctx, fmt, 4);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  if (error) PS_LOG("game", "print: %s", s.c_str());
  else PS_DEBUG("game", "print: %s", s.c_str());
  if (clobbered) LogHeapNeighbours(bad, before);
}
}  // namespace

// sub_8218BDB8 (printf(fmt, ...), 468 callers).
PPC_FUNC_IMPL(__imp__sub_8218BDB8);
PPC_FUNC(sub_8218BDB8) { GamePrint(ctx); }
