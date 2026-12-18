// The game's busy-waits, made to back off.
//
// On the console these loops spin a hardware thread until another thread (or
// the GPU) moves on; the 360 has six, and the game owns them. On a phone a
// spinning thread holds a core at full power for the whole race: heat, and
// clock speed taken from the threads doing work. Each wait here does what the
// game's does and sees the same values, but sleeps between checks once it has
// spun for a moment, so it wakes at most a fraction of a millisecond late.
//
// PS_SPIN=1 (desktop comparisons): the original spinning loops.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>

#include "rt.h"
#include "threads.h"

namespace {
bool Spin() {
  static const bool spin = getenv("PS_SPIN") != nullptr;
  return spin;
}

// One check of a wait loop has failed `n` times in a row: pause before the
// next. Spins first (the wait is often over within microseconds), then gives
// the core away, then sleeps in short steps.
void BackOff(uint32_t n) {
  if (n < 64) return;
  if (n < 128) {
    std::this_thread::yield();
    return;
  }
  std::this_thread::sleep_for(std::chrono::microseconds(100));
}

// The frame flag at 82C31FCC: the main thread sets it (hook PsFrameFlagSet
// after its store, recomp/prostreet.toml), RenderThread clears it (below).
// Each side waits for the other's store; checking it every 100 us was ~10,000
// wake-ups a second between them. Now they sleep until told, checking after
// 1, 2, 4 and then every 8 ms regardless.
std::mutex g_frameMu;
std::condition_variable g_frameCv;

void FrameFlagChanged() {
  { std::lock_guard<std::mutex> l(g_frameMu); }  // (a waiter checks the flag under the lock: no lost wake-up)
  g_frameCv.notify_all();
}

template <typename Done>
void WaitFrameFlag(uint32_t n, Done done) {
  if (n < 128) {
    BackOff(n);
    return;
  }
  std::unique_lock<std::mutex> l(g_frameMu);
  if (done()) return;
  if (g_frameCv.wait_for(l, std::chrono::milliseconds(1 << std::min(n - 128, 3u))) == std::cv_status::timeout)
    rt::g_timedChecks[rt::kCheckFrameFlag].fetch_add(1, std::memory_order_relaxed);
}
}  // namespace

void PsFrameFlagSet() { FrameFlagChanged(); }

// The handoff's plain stores, kept in order on ARM as they are on the Xbox CPU.
// Main thread (sub_8225D5C0): resets the command queue, sets the frame flag,
// adds the frame's commands, then sets the queue's "no more this frame" byte
// (82B51F54). RenderThread seeing the flag before the reset, or that byte before
// the last commands, would take the frame for finished and drop commands.
// Release before both stores (hooks in recomp/prostreet.toml); the reads that
// pair with them are fenced where they are made, below.
void PsFrameHandoffRelease() { std::atomic_thread_fence(std::memory_order_release); }
static void FrameHandoffAcquire() { std::atomic_thread_fence(std::memory_order_acquire); }

// Each routine below is the recompiled one (out/recomp/ppc/ppc_recomp.61.cpp)
// as it is, with a back-off in its wait loop.

// Frame handoff on the main thread: after timing the frame, waits while the
// flag at 82C31FCC is 1 (another thread finishing the previous frame), when
// the handoff is on (82C32218).
PPC_FUNC_IMPL(__imp__sub_8225D4F0);
PPC_EXTERN_FUNC(sub_82188570);
PPC_FUNC(sub_8225D4F0) {
	if (Spin()) {
		__imp__sub_8225D4F0(ctx, base);
		return;
	}
	PPC_FUNC_PROLOGUE();
	PPCRegister temp{};
	uint32_t ea{};
	// mflr r12
	ctx.r12.u64 = ctx.lr;
	// stw r12,-8(r1)
	PPC_STORE_U32(ctx.r1.u32 + -8, ctx.r12.u32);
	// stwu r1,-96(r1)
	ea = -96 + ctx.r1.u32;
	PPC_STORE_U32(ea, ctx.r1.u32);
	ctx.r1.u32 = ea;
	// mftb r11
	ctx.r11.u64 = PsGuestTimebase();
	// rldicl r10,r11,62,2
	ctx.r10.u64 = __builtin_rotateleft64(ctx.r11.u64, 62) & 0x3FFFFFFFFFFFFFFF;
	// lis r11,-32061
	ctx.r11.s64 = -2101149696;
	// rotlwi r4,r10,0
	ctx.r4.u64 = __builtin_rotateleft32(ctx.r10.u32, 0);
	// lwz r3,8136(r11)
	ctx.r3.u64 = PPC_LOAD_U32(ctx.r11.u32 + 8136);
	// bl 0x82188570
	ctx.lr = 0x8225D514;
	sub_82188570(ctx, base);
	// lis r11,-32061
	ctx.r11.s64 = -2101149696;
	// stfs f1,8120(r11)
	ctx.fpscr.disableFlushMode();
	temp.f32 = float(ctx.f1.f64);
	PPC_STORE_U32(ctx.r11.u32 + 8120, temp.u32);
	// lis r11,-32061
	ctx.r11.s64 = -2101149696;
	// lwz r11,8728(r11)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r11.u32 + 8728);
	// cmpwi cr6,r11,0
	ctx.cr6.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);
	// beq cr6,0x8225d53c
	if (ctx.cr6.eq) goto loc_8225D53C;
	// lis r11,-32061
	ctx.r11.s64 = -2101149696;
	// lwz r10,8140(r11); cmpwi cr6,r10,1; beq cr6,0x8225d530  (waits for the frame flag: backs off)
	for (uint32_t n = 0;; n++) {
		ctx.r10.u64 = PPC_LOAD_U32(ctx.r11.u32 + 8140);
		ctx.cr6.compare<int32_t>(ctx.r10.s32, 1, ctx.xer);
		if (!ctx.cr6.eq) break;
		const uint32_t flag = ctx.r11.u32 + 8140;
		WaitFrameFlag(n, [&] { return PPC_LOAD_U32(flag) != 1; });
	}
	FrameHandoffAcquire();  // (RenderThread's writes of the frame it finished)
loc_8225D53C:
	// addi r1,r1,96
	ctx.r1.s64 = ctx.r1.s64 + 96;
	// lwz r12,-8(r1)
	ctx.r12.u64 = PPC_LOAD_U32(ctx.r1.u32 + -8);
	// mtlr r12
	ctx.lr = ctx.r12.u64;
	// blr 
	return;
}

// D3D fence wait: called once per check while the GPU has not reached the
// fence (a short delay, then the GPU-hang check: 5 s without progress); it
// returns 1 to keep waiting. Back off between checks.
//
// Nearly all of it is one wait (called from 8287666C): D3D's Swap holds the
// game there for the frame before, ~20 ms of every frame, in menus too, and a
// check each 100 us was ~6,700 wake-ups a second on the device (0.0.9 b11). It
// waits for a fence the GPU stores (SignalStores), so it sleeps until that has
// landed (one wake-up a frame), checking every 32 ms regardless.
PPC_FUNC_IMPL(__imp__sub_8288DA68);
PPC_FUNC(sub_8288DA68) {
  const bool fence = uint32_t(ctx.lr) == 0x82876670;
  __imp__sub_8288DA68(ctx, base);
  if (Spin() || ctx.r3.u32 == 0) return;
  thread_local uint32_t n = 0;
  thread_local std::chrono::steady_clock::time_point last;
  auto now = std::chrono::steady_clock::now();
  if (now - last > std::chrono::milliseconds(2)) n = 0;
  static std::atomic<bool> untold{false};
  if (fence && !untold.load(std::memory_order_relaxed)) {
    // The caller's own test (82876678): r31 its device, r30 the fence. Passed
    // once it is no further behind the last one issued than the GPU's is.
    const uint32_t device = ctx.r31.u32, want = ctx.r30.u32;
    const std::function<bool()> passed = [base, device, want] {
      const uint32_t issued = PPC_LOAD_U32(device + 10908);
      return issued - want >= issued - PPC_LOAD_U32(PPC_LOAD_U32(device + 10896));
    };
    const std::function<bool(uint32_t)> reached = [base, device, want](uint32_t gpu) {
      const uint32_t issued = PPC_LOAD_U32(device + 10908);
      return issued - want >= issued - gpu;
    };
    if (n >= 16) {
      if (rt::Stopping()) rt::Park();  // (never left inside the wait's lock)
      static std::atomic<uint32_t> missed{0};  // checks in a row that found it passed with nothing having told us
      if (rt::WaitGpuEvent(passed, std::chrono::milliseconds(32), PPC_LOAD_U32(device + 10896), reached)) {
        missed = 0;
      } else {
        rt::g_timedChecks[rt::kCheckFence].fetch_add(1, std::memory_order_relaxed);
        if (passed() && !rt::Stopping() && ++missed == 4) {  // (one can be a store landing at that moment)
          untold = true;
          PS_LOG("gpu", "D3D's fence passes without an event: checked every 100 us");
        }
      }
    }
    n++;
  } else {
    if (n == 16) rt::GpuFlushWanted();  // (the renderer may hold the fence: Renderer::Signal)
    if (n >= 128) rt::g_timedChecks[rt::kCheckFence].fetch_add(1, std::memory_order_relaxed);
    BackOff(n++);
  }
  last = std::chrono::steady_clock::now();
}

// The render command queue (header 82B51F4C): the main thread adds entries
// (payload, function pointer, size; then the write pointer at +0x14 and the
// count at +0) while RenderThread runs them in sub_825E9D68. The game uses
// plain stores and loads; the Xbox CPU shows the stores to the other core in
// order, ARM need not. Without these, RenderThread could see the new count
// before the entry and call through a stale function pointer (0.0.9 b1: two
// device crashes, guest lr 825E9DC8, a call through 0). Hooks in
// recomp/prostreet.toml: a release before each of the 38 write-pointer stores,
// an acquire before RenderThread reads an entry's function pointer.
void PsRenderQueuePublish() { std::atomic_thread_fence(std::memory_order_release); }
void PsRenderQueueAcquire() { std::atomic_thread_fence(std::memory_order_acquire); }

// RenderThread's main loop: waits for the main thread to hand over a frame
// (the flag at 82C31FCC becomes non-zero), renders it, clears the flag, and
// times it. In menus and loading screens it waits most of the time. Never returns.
PPC_FUNC_IMPL(__imp__sub_8225D3B8);
PPC_EXTERN_FUNC(__savegprlr_25);
PPC_EXTERN_FUNC(sub_82188570);
PPC_EXTERN_FUNC(sub_825E9D68);
PPC_EXTERN_FUNC(sub_828489F0);
PPC_EXTERN_FUNC(sub_82A8EE80);
PPC_FUNC(sub_8225D3B8) {
	if (Spin()) {
		__imp__sub_8225D3B8(ctx, base);
		return;
	}
	PPC_FUNC_PROLOGUE();
	PPCRegister temp{};
	uint32_t ea{};
	// mflr r12
	ctx.r12.u64 = ctx.lr;
	// bl 0x82a4a88c
	ctx.lr = 0x8225D3C0;
	__savegprlr_25(ctx, base);
	// stwu r1,-144(r1)
	ea = -144 + ctx.r1.u32;
	PPC_STORE_U32(ea, ctx.r1.u32);
	ctx.r1.u32 = ea;
	// bl 0x828489f0
	ctx.lr = 0x8225D3C8;
	sub_828489F0(ctx, base);
	// lis r11,-32061
	ctx.r11.s64 = -2101149696;
	// li r10,4
	ctx.r10.s64 = 4;
	// lis r25,-32061
	ctx.r25.s64 = -2101149696;
	// lis r28,-32061
	ctx.r28.s64 = -2101149696;
	// lis r26,-32061
	ctx.r26.s64 = -2101149696;
	// stw r3,8148(r11)
	PPC_STORE_U32(ctx.r11.u32 + 8148, ctx.r3.u32);
	// li r29,0
	ctx.r29.s64 = 0;
	// lwz r11,0(r13)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r13.u32 + 0);
	// stwx r3,r10,r11
	PPC_STORE_U32(ctx.r10.u32 + ctx.r11.u32, ctx.r3.u32);
	// lis r11,-32075
	ctx.r11.s64 = -2102067200;
	// addi r30,r11,8012
	ctx.r30.s64 = ctx.r11.s64 + 8012;
loc_8225D3F4:
	// lwz r11,8140(r26); cmpwi cr6,r11,0; beq cr6,0x8225d3f4  (waits for a frame: backs off)
	for (uint32_t n = 0;; n++) {
		ctx.r11.u64 = PPC_LOAD_U32(ctx.r26.u32 + 8140);
		ctx.cr6.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);
		if (!ctx.cr6.eq) break;
		const uint32_t flag = ctx.r26.u32 + 8140;
		WaitFrameFlag(n, [&] { return PPC_LOAD_U32(flag) != 0; });
	}
	FrameHandoffAcquire();  // (the queue as the main thread reset it)
	// mftb r11
	ctx.r11.u64 = PsGuestTimebase();
	// lwz r31,8724(r28)
	ctx.r31.u64 = PPC_LOAD_U32(ctx.r28.u32 + 8724);
	// rldicl r11,r11,62,2
	ctx.r11.u64 = __builtin_rotateleft64(ctx.r11.u64, 62) & 0x3FFFFFFFFFFFFFFF;
	// rotlwi r27,r11,0
	ctx.r27.u64 = __builtin_rotateleft32(ctx.r11.u32, 0);
	// lwz r11,10888(r31)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r31.u32 + 10888);
	// cmplwi cr6,r11,0
	ctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);
	// beq cr6,0x8225d420
	if (ctx.cr6.eq) goto loc_8225D420;
	// bl 0x82a8ee80
	ctx.lr = 0x8225D420;
	sub_82A8EE80(ctx, base);
loc_8225D420:
	// bl 0x82a8ee80
	ctx.lr = 0x8225D424;
	sub_82A8EE80(ctx, base);
	// stw r3,10888(r31)
	PPC_STORE_U32(ctx.r31.u32 + 10888, ctx.r3.u32);
	// lwz r11,12(r30)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r30.u32 + 12);
	// cmplwi cr6,r11,0
	ctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);
	// beq cr6,0x8225d48c
	if (ctx.cr6.eq) goto loc_8225D48C;
loc_8225D434:
	// cmplwi cr6,r11,0
	ctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);
	// beq cr6,0x8225d460
	if (ctx.cr6.eq) goto loc_8225D460;
	// lbz r11,8(r30)
	ctx.r11.u64 = PPC_LOAD_U8(ctx.r30.u32 + 8);
	FrameHandoffAcquire();  // ("no more this frame": then the counts below are the last)
	// cmplwi cr6,r11,0
	ctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);
	// beq cr6,0x8225d458
	if (ctx.cr6.eq) goto loc_8225D458;
	// lwz r11,0(r30)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r30.u32 + 0);
	// lwz r10,4(r30)
	ctx.r10.u64 = PPC_LOAD_U32(ctx.r30.u32 + 4);
	// cmplw cr6,r11,r10
	ctx.cr6.compare<uint32_t>(ctx.r11.u32, ctx.r10.u32, ctx.xer);
	// beq cr6,0x8225d460
	if (ctx.cr6.eq) goto loc_8225D460;
loc_8225D458:
	// mr r11,r29
	ctx.r11.u64 = ctx.r29.u64;
	// b 0x8225d464
	goto loc_8225D464;
loc_8225D460:
	// li r11,1
	ctx.r11.s64 = 1;
loc_8225D464:
	// clrlwi r11,r11,24
	ctx.r11.u64 = ctx.r11.u32 & 0xFF;
	// cmplwi cr6,r11,0
	ctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);
	// bne cr6,0x8225d48c
	if (!ctx.cr6.eq) goto loc_8225D48C;
	// lwz r11,0(r30)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r30.u32 + 0);
	// mr r3,r30
	ctx.r3.u64 = ctx.r30.u64;
	// lwz r10,4(r30)
	ctx.r10.u64 = PPC_LOAD_U32(ctx.r30.u32 + 4);
	// subf r4,r10,r11
	ctx.r4.s64 = ctx.r11.s64 - ctx.r10.s64;
	FrameHandoffAcquire();  // (the count before the read and write pointers)
	// bl 0x825e9d68
	ctx.lr = 0x8225D484;
	sub_825E9D68(ctx, base);
	// lwz r11,12(r30)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r30.u32 + 12);
	// b 0x8225d434
	goto loc_8225D434;
loc_8225D48C:
	// lwz r11,8724(r28)
	ctx.r11.u64 = PPC_LOAD_U32(ctx.r28.u32 + 8724);
	// eieio 
	__atomic_thread_fence(__ATOMIC_ACQ_REL);
	// stw r29,10888(r11)
	PPC_STORE_U32(ctx.r11.u32 + 10888, ctx.r29.u32);
	// stw r29,8140(r26)
	PPC_STORE_U32(ctx.r26.u32 + 8140, ctx.r29.u32);
	FrameFlagChanged();  // (the main thread may be waiting for this)
	// mftb r11
	ctx.r11.u64 = PsGuestTimebase();
	// rldicl r11,r11,62,2
	ctx.r11.u64 = __builtin_rotateleft64(ctx.r11.u64, 62) & 0x3FFFFFFFFFFFFFFF;
	// mr r3,r27
	ctx.r3.u64 = ctx.r27.u64;
	// rotlwi r4,r11,0
	ctx.r4.u64 = __builtin_rotateleft32(ctx.r11.u32, 0);
	// bl 0x82188570
	ctx.lr = 0x8225D4B0;
	sub_82188570(ctx, base);
	// stfs f1,8116(r25)
	ctx.fpscr.disableFlushMode();
	temp.f32 = float(ctx.f1.f64);
	PPC_STORE_U32(ctx.r25.u32 + 8116, temp.u32);
	// b 0x8225d3f4
	goto loc_8225D3F4;
}
