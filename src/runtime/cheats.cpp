// The cheats of the launcher's Cheats tab. Each changes what one of the game's
// own routines does (addresses: CLAUDE.md, "Cheats"); with a cheat off its
// routines run as they are.
#include "cheats.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "car_cost.h"
#include "rt.h"

namespace {

rt::CheatChoice g_on;
bool g_rewardsDue = false;    // a career is loaded and hasn't had the codes' rewards looked at
bool g_inCareer = false;      // a career is loaded or started
std::atomic<bool> g_changed{false};  // ChangeCheats was called since the last frame
thread_local bool t_asIs = false;  // the game's own answer is wanted (the car's flags below)

constexpr uint32_t kCareer = 0x82BC4848;  // the career's address is here
constexpr uint32_t kBank = 0x1E0;
constexpr uint32_t kCodesEntered = 0x468;  // a bit for each secret code below 16, kept in its save
constexpr uint32_t kCash = 6005;  // the menus' number for the career's cash
constexpr uint32_t kUnlockEverything = 0x82C31AF6;
constexpr uint32_t kVehicle = 0x821432E0;  // the interface every car has
constexpr uint32_t kCodes = 0x83091964;    // the secret codes' manager
// Not the first two: Unlock Everything has a switch of its own, and "leipzig" was
// for a trade show and gives nothing.
constexpr int kFirstCode = 2, kLastCode = 16;
constexpr uint32_t kRepair = 15, kTotaled = 16;

float LdF(uint32_t a) {
  PPCRegister r;
  r.u32 = rt::Ld32(a);
  return r.f32;
}
void StF(uint32_t a, float v) {
  PPCRegister r;
  r.f32 = v;
  rt::St32(a, r.u32);
}

// Calls a game routine from a hook, as the routine hooked would.
template <class... A>
uint32_t Call(PPCContext& ctx, uint8_t* base, PPCFunc* fn, A... args) {
  PPCRegister* regs[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
  size_t i = 0;
  ((regs[i++]->s64 = int64_t(args)), ...);
  fn(ctx, base);
  return ctx.r3.u32;
}

// Is this the player's car? The game's own test for its scripts (sub_825FED38):
// who drives it, 0 a person. `interfaces` is the car's list of them, sorted
// pairs of name and object. Leaves the arguments as they were.
bool IsPlayer(PPCContext& ctx, uint8_t* base, uint32_t interfaces) {
  if (!interfaces) return false;
  uint32_t vehicle = 0;
  for (uint32_t p = rt::Ld32(interfaces), end = rt::Ld32(interfaces + 4); p < end && !vehicle; p += 8)
    if (rt::Ld32(p) == kVehicle) vehicle = rt::Ld32(p + 4);
  if (!vehicle) return false;
  PPCFunc* driver = rt::LookupFunction(rt::Ld32(rt::Ld32(vehicle) + 0x7C));
  if (!driver) return false;
  const PPCRegister r3 = ctx.r3, r4 = ctx.r4, r5 = ctx.r5, r6 = ctx.r6, r7 = ctx.r7, r8 = ctx.r8, f1 = ctx.f1, f2 = ctx.f2;
  const bool player = Call(ctx, base, driver, vehicle) == 0;
  ctx.r3 = r3, ctx.r4 = r4, ctx.r5 = r5, ctx.r6 = r6, ctx.r7 = r7, ctx.r8 = r8, ctx.f1 = f1, ctx.f2 = f2;
  return player;
}

// A car's parts have the car at +0x2C, and it has its interfaces at +4.
bool PartOfPlayer(PPCContext& ctx, uint8_t* base, uint32_t part) {
  const uint32_t car = rt::Ld32(part + 0x2C);
  return car && IsPlayer(ctx, base, rt::Ld32(car + 4));
}

// Infinite Cash: the career's own cash, so it is saved and stays when the cheat is
// turned off.
void FillCash() {
  const uint32_t career = rt::Ld32(kCareer);
  if (!g_on.infiniteCash || !g_inCareer || !career) return;
  const int32_t cash = int32_t(rt::Ld32(career + kBank));
  if (cash == rt::kFullCash) return;
  PS_LOG("cheats", "cash: %d -> %d", cash, rt::kFullCash);
  rt::St32(career + kBank, uint32_t(rt::kFullCash));
}

}  // namespace

static void LogOn(const rt::CheatChoice& c) {
  std::string on;
  auto add = [&](bool is, const char* name) {
    if (is) on += std::string(on.empty() ? "" : ", ") + name;
  };
  add(c.infiniteCash, "Infinite Cash");
  add(c.infiniteNitrous, "Infinite Nitrous");
  add(c.nitrousRefill, "Nitrous Instant Refill");
  add(c.noDamage, "No Damage");
  add(c.neverBlowEngine, "Never Blow Engine");
  add(c.infiniteMarkers, "Infinite Repair Markers");
  add(c.maxGrip, "Always Max Grip");
  add(c.unlockCars, "Unlock All Cars");
  add(c.unlockEverything, "Unlock Everything");
  add(c.codeRewards, "Unlock Secret Code Rewards");
  PS_LOG("cheats", "on: %s", on.empty() ? "none" : on.c_str());
}

void rt::SetCheats(const CheatChoice& c) {
  g_on = c;
  g_rewardsDue = g_inCareer = false;
  g_changed = false;
  LogOn(g_on);
}

void rt::ChangeCheats(const CheatChoice& c) {
  g_on.infiniteCash = c.infiniteCash;
  g_on.infiniteNitrous = c.infiniteNitrous;
  g_on.nitrousRefill = c.nitrousRefill;
  g_on.noDamage = c.noDamage;
  g_on.neverBlowEngine = c.neverBlowEngine;
  g_on.infiniteMarkers = c.infiniteMarkers;
  g_on.maxGrip = c.maxGrip;
  g_on.unlockCars = c.unlockCars;
  g_on.unlockEverything = c.unlockEverything;
  g_on.codeRewards = c.codeRewards;
  g_changed.store(true, std::memory_order_release);
}

void rt::CheatsStart() {
  // The flag the code "unlockallthings" sets; the game only ever sets it.
  if (g_on.unlockEverything) St8(kUnlockEverything, 1);
}

// The rest of the switches are looked at each time they matter.
void rt::CheatsFrame() {
  if (!g_changed.load(std::memory_order_relaxed) || !g_changed.exchange(false, std::memory_order_acquire)) return;
  St8(kUnlockEverything, g_on.unlockEverything ? 1 : 0);
  g_rewardsDue = g_on.codeRewards && g_inCareer;  // (given when the menus next ask for the cash)
  FillCash();
  LogOn(g_on);
}

// ---- Cash ----

// The career being read from the save, and a new one.
PPC_FUNC_IMPL(__imp__sub_8236C3F8);
PPC_FUNC(sub_8236C3F8) {
  __imp__sub_8236C3F8(ctx, base);
  const uint32_t r = ctx.r3.u32;
  g_inCareer = true;
  FillCash();
  g_rewardsDue = g_on.codeRewards;
  ctx.r3.u64 = r;
}
PPC_EXTERN_FUNC(sub_823B8AD0);
PPC_EXTERN_FUNC(sub_823B8CB8);
PPC_FUNC_IMPL(__imp__sub_82564BB8);
PPC_FUNC(sub_82564BB8) {
  if (g_on.codeRewards) {  // it gives a new career the rewards of every code entered before
    const PPCRegister r3 = ctx.r3;
    for (int code = kFirstCode; code <= kLastCode; code++)
      if (!(Call(ctx, base, sub_823B8AD0, kCodes, code) & 0xFF)) Call(ctx, base, sub_823B8CB8, kCodes, code);
    ctx.r3 = r3;
    PS_LOG("cheats", "secret codes: all, for the new career");
  }
  __imp__sub_82564BB8(ctx, base);
  g_inCareer = true;
  g_rewardsDue = false;
  FillCash();
}

// A career being cleared. (A new one is cleared, saved, and only then started.)
PPC_FUNC_IMPL(__imp__sub_8236C090);
PPC_FUNC(sub_8236C090) {
  __imp__sub_8236C090(ctx, base);
  g_inCareer = g_rewardsDue = false;
}

// With Infinite Cash on, it stays full: the menus add to the cash or take from it
// (sub_82376910), or set it to what they were told less the price (sub_82376408).
PPC_FUNC_IMPL(__imp__sub_82376408);
PPC_FUNC(sub_82376408) {
  if (g_on.infiniteCash && g_inCareer && ctx.r4.u32 == kCash) ctx.r5.s64 = rt::kFullCash;
  __imp__sub_82376408(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_82376910);
PPC_FUNC(sub_82376910) {
  if (g_on.infiniteCash && g_inCareer && ctx.r4.u32 == kCash) ctx.r5.s64 = 0;
  __imp__sub_82376910(ctx, base);
}

// ---- Secret codes ----

// Enters every code the career hasn't had, as the game's menu does (sub_82791290)
// and with the rewards that follow (sub_82791E90). The career's save keeps which
// it had; the codes' own flags, which the game asks elsewhere, start each run
// clear. The last one isn't kept: it only makes a car free in the Car Lot.
PPC_EXTERN_FUNC(sub_823B8FE8);
PPC_EXTERN_FUNC(sub_822AD658);
PPC_EXTERN_FUNC(sub_8235D810);
PPC_EXTERN_FUNC(sub_82363CC8);

static void GiveCodeRewards(PPCContext& ctx, uint8_t* base) {
  std::string given;
  for (int code = kFirstCode; code <= kLastCode; code++) {
    if (code < 16 && rt::Ld32(rt::Ld32(kCareer) + kCodesEntered) >> code & 1) continue;
    if (code == 4 || code == 5 || code == 11 || code == 15) {  // a car: the garage holds 53
      const uint32_t garage = Call(ctx, base, sub_8235D810, Call(ctx, base, sub_822AD658, 0));
      if (int32_t(Call(ctx, base, sub_82363CC8, garage)) >= 53) continue;
    }
    if (!(Call(ctx, base, sub_823B8CB8, kCodes, code) & 0xFF)) continue;
    Call(ctx, base, sub_823B8FE8, kCodes, code);
    given += " " + std::to_string(code);
  }
  PS_LOG("cheats", "secret codes given:%s", given.c_str());
  FillCash();  // (not that and the rewards)
}

PPC_FUNC_IMPL(__imp__sub_82376E88);
PPC_FUNC(sub_82376E88) {
  const uint32_t out = ctx.r4.u32;
  if (g_rewardsDue) {  // the career's menus are up: everything the rewards go into is loaded
    g_rewardsDue = false;
    const PPCRegister r3 = ctx.r3;
    GiveCodeRewards(ctx, base);
    ctx.r3 = r3, ctx.r4.u64 = out;
  }
  __imp__sub_82376E88(ctx, base);
}

// ---- Nitrous ----
// r3 the engine: +0x10C what is left of the shot in use (1 to 0), +0x114 the
// wait for the next, +0x118 the shots left.
PPC_FUNC_IMPL(__imp__sub_8222B6F8);
PPC_FUNC(sub_8222B6F8) {
  const uint32_t engine = ctx.r3.u32;
  if (!(g_on.infiniteNitrous || g_on.nitrousRefill) || !PartOfPlayer(ctx, base, engine))
    return __imp__sub_8222B6F8(ctx, base);
  const int32_t shots = int32_t(rt::Ld32(engine + 0x118));
  if (g_on.nitrousRefill) StF(engine + 0x114, 0);
  __imp__sub_8222B6F8(ctx, base);
  if (g_on.infiniteNitrous && int32_t(rt::Ld32(engine + 0x118)) < shots) rt::St32(engine + 0x118, uint32_t(shots));
}

// ---- Damage ----
// A hit on a car's body: r3 its damage, which has the car's interfaces at +0x6A8.
PPC_FUNC_IMPL(__imp__sub_821A2F40);
PPC_FUNC(sub_821A2F40) {
  if (g_on.noDamage && IsPlayer(ctx, base, rt::Ld32(ctx.r3.u32 + 0x6A8))) return;
  __imp__sub_821A2F40(ctx, base);
}

// ---- Engine ----
// r3 the engine + 0x7C. Blows it (true if it wasn't yet), and has it blow later.
PPC_FUNC_IMPL(__imp__sub_822297F8);
PPC_FUNC(sub_822297F8) {
  if (g_on.neverBlowEngine && PartOfPlayer(ctx, base, ctx.r3.u32 - 0x7C)) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_822297F8(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_82229770);
PPC_FUNC(sub_82229770) {
  if (g_on.neverBlowEngine && PartOfPlayer(ctx, base, ctx.r3.u32 - 0x7C)) return;
  __imp__sub_82229770(ctx, base);
}

// ---- Repair markers ----
// r3 the manager, r4 the marker. Takes one, and counts them.
PPC_FUNC_IMPL(__imp__sub_82373DE8);
PPC_FUNC(sub_82373DE8) {
  if (g_on.infiniteMarkers && (ctx.r4.u32 == kRepair || ctx.r4.u32 == kTotaled)) return;
  __imp__sub_82373DE8(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_82373EB0);
PPC_FUNC(sub_82373EB0) {
  const uint32_t marker = ctx.r4.u32;
  __imp__sub_82373EB0(ctx, base);
  if (g_on.infiniteMarkers && (marker == kRepair || marker == kTotaled) && ctx.r3.s32 < 1) ctx.r3.u64 = 1;
}

// What the race days' menus use: r4 where the count goes, or -1 to use one up
// (true if there was one). Outside the career a race day has markers of its own.
static void MarkerCount(PPCContext& ctx, uint8_t* base, PPCFunc* game) {
  const uint32_t out = ctx.r4.u32;
  game(ctx, base);
  if (g_on.infiniteMarkers && int32_t(rt::Ld32(out)) < 1) rt::St32(out, 1);
}
static void MarkerAdd(PPCContext& ctx, uint8_t* base, PPCFunc* game) {
  if (!g_on.infiniteMarkers || ctx.r4.s32 >= 0) return game(ctx, base);
  ctx.r3.u64 = 1;
}
PPC_FUNC_IMPL(__imp__sub_82377AE0);
PPC_FUNC(sub_82377AE0) { MarkerCount(ctx, base, __imp__sub_82377AE0); }
PPC_FUNC_IMPL(__imp__sub_82377A20);
PPC_FUNC(sub_82377A20) { MarkerCount(ctx, base, __imp__sub_82377A20); }
PPC_FUNC_IMPL(__imp__sub_823783E8);
PPC_FUNC(sub_823783E8) { MarkerAdd(ctx, base, __imp__sub_823783E8); }
PPC_FUNC_IMPL(__imp__sub_82378308);
PPC_FUNC(sub_82378308) { MarkerAdd(ctx, base, __imp__sub_82378308); }

// ---- Drag burnout ----
// A car's chassis, each step: +0x3E8 is set during a drag race's burnout, and
// +0x3DC is the grip it has given so far, 0 to 1, kept for the race.
PPC_FUNC_IMPL(__imp__sub_822224F8);
PPC_FUNC(sub_822224F8) {
  const uint32_t chassis = ctx.r3.u32;
  __imp__sub_822224F8(ctx, base);
  if (g_on.maxGrip && rt::Ld8(chassis + 0x3E8) && PartOfPlayer(ctx, base, chassis)) StF(chassis + 0x3DC, 1.0f);
}

// ---- Car Lot ----
PPC_FUNC_IMPL(__imp__sub_82366D28);
PPC_EXTERN_FUNC(sub_823670A0);

// A car's premium (+ needs a pack) and Collector's Edition flags. Unlock All Cars
// clears them for the ones that aren't the player's to have for free, and a mod that
// puts a price on the packs' cars (mods.h) the premium one for those that are: a
// premium car with a price would want MS points, without the flag it sells for cash.
static void CarFlag(PPCContext& ctx, uint8_t* base, PPCFunc* game, bool premium) {
  const uint32_t car = ctx.r3.u32;
  game(ctx, base);
  if (t_asIs || !ctx.r3.u8) return;
  const bool cost = premium && rt::PackCarCostsCash(ctx, base, car);
  if (!g_on.unlockCars && !cost) return;
  t_asIs = true;
  const bool free = (Call(ctx, base, __imp__sub_82366D28, car) & 0xFF) || (Call(ctx, base, sub_823670A0, car) & 0xFF);
  t_asIs = false;
  ctx.r3.u64 = free ? !cost : !g_on.unlockCars;
}
PPC_FUNC_IMPL(__imp__sub_82366E20);
PPC_FUNC(sub_82366E20) { CarFlag(ctx, base, __imp__sub_82366E20, true); }
PPC_FUNC_IMPL(__imp__sub_82366F60);
PPC_FUNC(sub_82366F60) { CarFlag(ctx, base, __imp__sub_82366F60, false); }

// Does a car need a tier the career hasn't reached?
PPC_FUNC_IMPL(__imp__sub_82367220);
PPC_FUNC(sub_82367220) {
  if (!g_on.unlockCars) return rt::CarTierReached(ctx, base, __imp__sub_82367220);
  ctx.r3.u64 = 1;
}

#ifndef __APPLE__
// Desktop tests: PS_CHEATS="infcash,nos,refill,nodamage,engine,markers,grip,cars,all,codes"
// PS_CHEATS_THEN="<seconds>:<list>" changes them to that list while the game runs.
static rt::CheatChoice ParseCheats(const char* e) {
  const std::string s = "," + std::string(e) + ",";
  auto has = [&](const char* n) { return s.find("," + std::string(n) + ",") != s.npos; };
  rt::CheatChoice c;
  c.infiniteCash = has("infcash"), c.infiniteNitrous = has("nos"), c.nitrousRefill = has("refill");
  c.noDamage = has("nodamage"), c.neverBlowEngine = has("engine"), c.infiniteMarkers = has("markers");
  c.maxGrip = has("grip"), c.unlockCars = has("cars"), c.unlockEverything = has("all"), c.codeRewards = has("codes");
  return c;
}
static const bool g_fromEnvironment = [] {
  if (const char* e = getenv("PS_CHEATS")) rt::SetCheats(ParseCheats(e));
  if (const char* e = getenv("PS_CHEATS_THEN"); e && strchr(e, ':'))
    std::thread([e] {
      std::this_thread::sleep_for(std::chrono::seconds(atoi(e)));
      rt::ChangeCheats(ParseCheats(strchr(e, ':') + 1));
    }).detach();
  return true;
}();
#endif
