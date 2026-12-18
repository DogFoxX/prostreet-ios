// Checks on game routines that are hard to debug from a crash alone.
// Each overrides the recompiled (weak) function and calls the original.
#include <cstring>
#include <vector>

#include "boot.h"
#include "rt.h"
#include "threads.h"

PPC_FUNC_IMPL(__imp__sub_825E3F30);

namespace {
// Top-level chunks of decompressed data are little-endian {id, size} headers
// followed by size bytes; they must tile the buffer exactly.
bool ChunksTile(uint32_t p, uint32_t size) {
  uint32_t end = p + size;
  while (p + 8 <= end) {
    uint32_t len = __builtin_bswap32(rt::Ld32(p + 4));
    if (len > end - p - 8) return false;
    p += 8 + len;
  }
  return p == end || end - p < 8;
}
// Reference JDLZ decoder: two flag streams select literal / short / long copies.
bool Jdlz(const uint8_t* in, uint32_t inSize, std::vector<uint8_t>& out) {
  uint32_t ip = 16, op = 0, f1 = 1, f2 = 1;
  while (ip < inSize && op < out.size()) {
    if (f1 == 1) f1 = in[ip++] | 0x100u;
    if (f2 == 1) f2 = in[ip++] | 0x100u;
    if (f1 & 1) {
      uint32_t len, dist;
      if (f2 & 1) {
        len = (in[ip + 1] | ((in[ip] & 0xF0u) << 4)) + 3;
        dist = (in[ip] & 0x0Fu) + 1;
      } else {
        dist = (in[ip + 1] | ((in[ip] & 0xE0u) << 3)) + 17;
        len = (in[ip] & 0x1Fu) + 3;
      }
      ip += 2;
      if (dist > op) return false;
      for (uint32_t i = 0; i < len && op < out.size(); i++, op++) out[op] = out[op - dist];
      f2 >>= 1;
    } else {
      out[op++] = in[ip++];
    }
    f1 >>= 1;
  }
  return op == out.size();
}
}  // namespace

namespace {
struct Decompression {
  uint32_t magic, src, inSize, dst, outSize;
  bool ok;
};
Decompression g_recent[8];
std::atomic<uint32_t> g_recentSeq{0};
}  // namespace

namespace rt {
void DumpRecentDecompressions() {
  uint32_t n = g_recentSeq;
  for (uint32_t i = n > 8 ? n - 8 : 0; i < n; i++) {
    const Decompression& d = g_recent[i % 8];
    PS_LOG("crash", "decompress #%u %08X %08X (%X) -> %08X (%X)%s", i, d.magic, d.src, d.inSize, d.dst, d.outSize,
           d.ok ? "" : " MISMATCH");
  }
}
}  // namespace rt

// Bundle decompression (RAWW / HUFF / COMP / JDLZ): (src, dst) -> bytes written.
PPC_FUNC(sub_825E3F30) {
  uint32_t src = ctx.r3.u32, dst = ctx.r4.u32;
  uint32_t magic = src ? rt::Ld32(src) : 0, outSize = src ? rt::Ld32(src + 8) : 0, inSize = src ? rt::Ld32(src + 12) : 0;
  __imp__sub_825E3F30(ctx, base);
  rt::HostScope host;  // allocates and logs: not a place to be frozen
  static std::atomic<uint32_t> count{0};
  uint32_t n = count++;
  bool ok = true;
  if (dst && magic == 0x5A4C444A /* "JDLZ" as the game reads it */ && outSize <= 0x4000000) {
    std::vector<uint8_t> ref(outSize);
    bool decoded = Jdlz(rt::Host(src), inSize, ref);
    uint32_t diff = 0;
    while (diff < outSize && ref[diff] == *rt::Host(dst + diff)) diff++;
    ok = decoded && diff == outSize;
    if (!ok)
      PS_LOG("bundle", "JDLZ check #%u: %s, first difference at +%X of %X", n,
             decoded ? "reference decoded" : "reference failed", diff, outSize);
  }
  g_recent[g_recentSeq++ % 8] = {magic, src, inSize, dst, outSize, ok};
  if (n < 4 || !ok) {
    char m[5] = {char(magic >> 24), char(magic >> 16), char(magic >> 8), char(magic), 0};
    PS_LOG("bundle", "decompress #%u %s %08X (%X bytes) -> %08X (%X bytes, returned %X)%s", n, m, src, inSize, dst,
           outSize, ctx.r3.u32, ok ? "" : ": MISMATCH");
    if (!ok)
      PS_LOG("bundle", "  output head %08X %08X %08X %08X", rt::Ld32(dst), rt::Ld32(dst + 4), rt::Ld32(dst + 8),
             rt::Ld32(dst + 12));
  }
}

// Game heap free (pool, block header, size): PS_WATCH_FREE=<addr> logs who frees it.
PPC_FUNC_IMPL(__imp__sub_8218FDA0);
PPC_FUNC(sub_8218FDA0) {
  static uint32_t watch = getenv("PS_WATCH_FREE") ? (uint32_t)strtoul(getenv("PS_WATCH_FREE"), nullptr, 16) : 0;
  uint32_t blk = ctx.r4.u32, size = ctx.r5.u32;
  if (watch && watch >= blk && watch < blk + size + 16)
    PS_LOG("heap", "free %08X+%X (pool %08X)%s", blk, size, ctx.r3.u32, rt::GuestBacktrace(&ctx).c_str());
  __imp__sub_8218FDA0(ctx, base);
}

// TU2: the caller at 822632E4 tests this predicate before it submits (or
// queues) sub_82283B00: DownScale2x2ForMotionBlur, motionblur, composite_blur.
// Preserve the game's camera-history update; change only this caller's result.
namespace {
std::atomic<bool> g_motionBlur{true};
}
void rt::SetMotionBlur(bool enabled) { g_motionBlur.store(enabled, std::memory_order_relaxed); }

PPC_FUNC_IMPL(__imp__sub_822836B8);
PPC_FUNC(sub_822836B8) {
  bool disable = ctx.lr == 0x822632E8 && !g_motionBlur.load(std::memory_order_relaxed);
  __imp__sub_822836B8(ctx, base);
  if (disable) ctx.r3.u64 = 0;
}
