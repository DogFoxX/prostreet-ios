// Touch driving controls (touch_drive.h). Title Update 2 addresses.
//
// The race's HUD (FEngHud) has up to 24 parts at +0x2E8, and at +0x348 a bit for each that is
// shown. sub_824B3B80 works those out each frame, with the car's nitrous and turbo in them, and
// sub_824B4040 shows and hides the parts. So the gauges are left out there, as the game does it.
#include "touch_drive.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "files.h"
#include "gyro.h"
#include "rt.h"
#include "touch_ui.h"

using namespace rt;
using Clock = std::chrono::steady_clock;

namespace {
constexpr uint32_t kParts = 0x2E8;
enum Part { kTach = 0, kNitrous = 9, kBoost = 10, kMinimap = 11, kLookBack = 17, kBurnout = 22 };
constexpr uint64_t Bit(Part p) { return 1ull << p; }

// Tachometer: +0x14 how many pieces its scale has, +0x128 the rpm at its end, +0x12C the first
// piece of the red ones, +0x148 the car's values, which its first function but two reads again:
// (all from +0x148) +0xC speed, +0x10 1: km/h, +0x14 gear, +0x1C and +0x20 a perfect shift's rpm,
// +0x24 rpm, +0x34 ABS, +0x35 stability, +0x36 traction, +0x40 the kind of race.
constexpr uint32_t kTachValues = 0x148;
// The same for nitrous (made on the stack each time): +8 the player, +0xC shots, +0x10 how much,
// +0x14 no shot left.
constexpr uint32_t kNitrousValues = 0x820A5444, kReadNitrous = 0x823AB4C0;
constexpr uint32_t kCarStats = 0x82B586E0;  // the game's statistics of each car: 0x7DB boost, 0x7DC its most

float LdF(uint32_t a) {
  const uint32_t v = Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
void StF(uint32_t a, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  St32(a, v);
}

// A call into the game from one of its own functions: the registers are put back.
struct Guest {
  PPCContext& ctx = CurrentContext();
  PPCContext saved = ctx;
  uint32_t scratch = (saved.r1.u32 - 0x200) & ~0xFu;  // 64 bytes
  Guest() { ctx.r1.u64 = scratch - 0x200; }
  ~Guest() { ctx = saved; }
  uint32_t operator()(uint32_t f, std::initializer_list<uint64_t> args) { return uint32_t(CallGuest(f, args)); }
  uint32_t Virtual(uint32_t object, uint32_t slot) { return (*this)(Ld32(Ld32(object) + slot), {object}); }
};

std::atomic<uint32_t> g_held{0}, g_latched{0}, g_reads{0};
std::atomic<int64_t> g_pressedAt{0};
std::atomic<float> g_steer{0};
std::atomic<float> g_mapX{0}, g_mapBottom{0}, g_mapScale{0};  // (menu engine units; scale 0: not set)

std::atomic<bool> g_launch{true};
std::atomic<int> g_launchGas{-1};  // the trigger launch control wants (-1: it isn't at work)

std::mutex g_mu;
DriveGauges g_gauges;
Clock::time_point g_gaugesAt;
uint64_t g_wanted = 0;  // the parts the game wanted shown

float CarStat(uint32_t id, uint32_t key) {
  const uint32_t stats = Ld32(kCarStats);
  if (!stats) return 0;
  Guest call;
  St32(call.scratch, 0);
  call(Ld32(Ld32(stats) + 8), {stats, id, call.scratch, key, uint64_t(-1), uint64_t(-1)});
  const float f = LdF(call.scratch);
  return std::isfinite(f) ? f : 0;
}

// Launch control: the trigger that brings the rpm to the middle of the range, from where the rpm will be a few frames
// on at the rate it changes now. Each update of the HUD.
int LaunchGas(const DriveGauges& g) {
  static float before = 0;
  static Clock::time_point at;
  const auto now = Clock::now();
  const float dt = std::chrono::duration<float>(now - at).count();
  const float rate = dt > 0.001f && dt < 0.2f ? (g.rpm - before) / dt : 0;
  before = g.rpm, at = now;
  if (!g_launch || !g.controls || !g.drag || g.burnout || g.gear != 1 || g.speed > 5 || g.perfectHigh <= g.perfectLow || g.perfectLow <= 0)
    return -1;
  const float middle = (g.perfectLow + g.perfectHigh) / 2;
  // (4% holds an engine in neutral about there, measured)
  const float gas = 0.04f + (middle - (g.rpm + rate * 0.06f)) / (g.perfectHigh - g.perfectLow);
  return int(std::lround(std::clamp(gas, 0.f, 1.f) * 255));
}

void ReadGauges(uint32_t hud, uint32_t player) {
  DriveGauges g;
  const uint32_t tach = Ld32(hud + kParts + 4 * kTach);
  if (!tach || !player) return;
  const uint32_t v = tach + kTachValues;
  { Guest call; call.Virtual(v, 8); }  // (while it is hidden the game doesn't)
  // A race's introduction has a HUD with next to nothing on it: no controls until the gauges are up. The
  // burnout before a drag race has a gauge of its own, for the tyres' grip, which stays.
  g.speedo = g_wanted & (Bit(kTach) | Bit(kBurnout));
  g.controls = g.speedo && PlayedByTouch() && Driving();
  const uint32_t race = Ld32(v + 0x40);
  g.drag = race == 6 || race == 7;
  g.burnout = g_wanted & Bit(kBurnout);
  g.speed = LdF(v + 0xC);
  g.kmh = Ld32(v + 0x10) == 1;
  g.gear = int(Ld32(v + 0x14));
  g.rpm = LdF(v + 0x24);
  g.maxRpm = std::max(float(Ld32(tach + 0x128)), 1000.f);
  const uint32_t pieces = Ld32(tach + 0x14);
  if (pieces) g.redline = g.maxRpm * float(Ld32(tach + 0x12C)) / float(pieces);
  if (g.drag && g.gear >= 1 && g.gear != int(Ld32(v + 0x18))) g.perfectLow = LdF(v + 0x1C), g.perfectHigh = LdF(v + 0x20);
  g_launchGas = LaunchGas(g);
  g.abs = Ld8(v + 0x34), g.stability = Ld8(v + 0x35), g.traction = Ld8(v + 0x36);

  g.nitrous = g_wanted & Bit(kNitrous);
  if (g.nitrous) {
    Guest call;
    const uint32_t n = call.scratch;
    memset(Host(n), 0, 0x20);
    St32(n, kNitrousValues);
    St32(n + 8, player);
    call(kReadNitrous, {n});
    g.shots = int(Ld32(n + 0xC));
    g.nitrousLeft = std::clamp(LdF(n + 0x10), 0.f, 1.f);
    g.nitrousEmpty = Ld8(n + 0x14);
    // In use while it gets less, until it gets more again.
    static float before = 1;
    static bool used = false;
    if (g.nitrousLeft < before - 0.0005f) used = true;
    else if (g.nitrousLeft > before + 0.0005f || g.nitrousLeft <= 0) used = false;
    before = g.nitrousLeft;
    g.nitrousUsed = used;
  }
  g.turbo = g_wanted & Bit(kBoost);
  if (g.turbo) {
    uint32_t key;
    { Guest call; key = call.Virtual(player, 0x1C); }
    const float most = CarStat(0x7DC, key);
    g.boost = most > 0 ? std::clamp(CarStat(0x7DB, key) / most, 0.f, 1.f) : 0;
  }
  std::lock_guard<std::mutex> l(g_mu);
  g_gauges = g;
  g_gaugesAt = Clock::now();
}

// The minimap: all of it (the track's picture, the cars, the finish line) is in one group of the
// menu engine's, +0x30, whose place and scale go to everything in it. +0x1C is the track's picture.
// An object's data (+0x2C): +0x1C x, +0x20 y, +0x38 width, +0x3C height, or of a group: its scale, 0.7 here.
struct Moved {
  uint32_t group = 0;
  float x = 0, y = 0, sx = 1, sy = 1;      // as the game has it
  float setX = 0, setY = 0, setScale = 0;  // as last put
  std::vector<uint32_t> parents;           // the data of the groups it is in: their places add to its own
};
Moved g_map;

// The groups an object is in, from a list of objects (next at +4; a group, kind 5, has its own at +0x64).
bool FindParents(uint32_t list, uint32_t object, std::vector<uint32_t>* parents) {
  if (parents->size() > 12) return false;
  for (int n = 0; list && n < 4096; n++, list = Ld32(list + 4)) {
    if (list == object) return true;
    if (Ld32(list + 0x18) != 5 || !Ld32(list + 0x60) || !Ld32(list + 0x2C)) continue;
    parents->push_back(Ld32(list + 0x2C));
    if (FindParents(Ld32(list + 0x64), object, parents)) return true;
    parents->pop_back();
  }
  return false;
}

std::vector<uint32_t> ParentsOf(uint32_t object) {
  std::vector<uint32_t> parents;
  const uint32_t engine = Ld32(0x82C32A9C) ? Ld32(Ld32(0x82C32A9C)) : 0;  // (its open packages: +0xE0)
  for (uint32_t p = engine ? Ld32(engine + 0xE0) : 0, n = 0; p && n < 64; p = Ld32(p + 4), n++) {
    if (FindParents(Ld32(p + 0x4C), object, &parents)) break;
    parents.clear();
  }
  return parents;
}

// Puts a group where the minimap goes (SetTouchMinimap), or back where the game had it. offX, offY: from
// the group's place to the middle of the bottom of what is seen of it, at the game's own scale.
void Place(Moved& m, uint32_t group, float offX, float offY, float scaleTo) {
  const uint32_t d = Ld32(group + 0x2C);
  const float x = LdF(d + 0x1C), y = LdF(d + 0x20);
  if (m.group != group || x != m.setX || y != m.setY) {  // (a new race, or the game moved it)
    const bool same = m.group == group;
    m = {group, x, y, same ? m.sx : LdF(d + 0x38), same ? m.sy : LdF(d + 0x3C), x, y, 0,
         same ? m.parents : ParentsOf(group)};
  }
  float wantX = m.x, wantY = m.y, scale = 1;
  if (scaleTo > 0 && PlayedByTouch()) {
    scale = scaleTo;
    float inX = 0, inY = 0;
    for (uint32_t p : m.parents) inX += LdF(p + 0x1C), inY += LdF(p + 0x20);
    wantX = g_mapX.load() - inX - scale * offX;
    wantY = g_mapBottom.load() - inY - scale * offY;
  }
  if (wantX == m.setX && wantY == m.setY && scale == m.setScale) return;
  StF(d + 0x1C, wantX);
  StF(d + 0x20, wantY);
  StF(d + 0x38, m.sx * scale);
  StF(d + 0x3C, m.sy * scale);
  St32(group + 0x1C, Ld32(group + 0x1C) | 0x02400000);  // (worked out again, with what is in it)
  m.setX = wantX, m.setY = wantY, m.setScale = scale;
}

void PlaceMinimap(uint32_t hud) {
  const uint32_t map = Ld32(hud + kParts + 4 * kMinimap);
  const uint32_t group = map ? Ld32(map + 0x30) : 0, track = map ? Ld32(map + 0x1C) : 0;
  const uint32_t t = track ? Ld32(track + 0x2C) : 0;
  if (!group || !Ld32(group + 0x2C) || !t) {
    g_map = {};
    return;
  }
  const uint32_t d = Ld32(group + 0x2C);
  const float sx = g_map.group == group ? g_map.sx : LdF(d + 0x38), sy = g_map.group == group ? g_map.sy : LdF(d + 0x3C);
  Place(g_map, group, sx * LdF(t + 0x1C), sy * (LdF(t + 0x20) + LdF(t + 0x3C) / 2), g_mapScale.load());
}

#ifndef __APPLE__
// Desktop tests: PS_TOUCH_DRIVE="<seconds>:<held, TouchControl bits>:<steer>,..." from then on,
// counted from PS_HOST_ANCHOR's file when that is set, else from the first reading.
// PS_TOUCH_MAP="<x>:<bottom>:<scale>:<screen's w>:<h>": SetTouchMinimap.
void Scripted() {
  static const bool mapped = [] {
    double x, b, k, w, h;
    const char* m = getenv("PS_TOUCH_MAP");
    if (m && sscanf(m, "%lf:%lf:%lf:%lf:%lf", &x, &b, &k, &w, &h) == 5) SetTouchMinimap(x, b, k, w, h);
    return true;
  }();
  (void)mapped;
  struct Step {
    double t;
    uint32_t held;
    float steer;
  };
  static std::vector<Step> steps = [] {
    std::vector<Step> v;
    for (const char* s = getenv("PS_TOUCH_DRIVE"); s && *s;) {
      Step e{};
      if (sscanf(s, "%lf:%u:%f", &e.t, &e.held, &e.steer) == 3) v.push_back(e);
      s = strchr(s, ',');
      if (s) s++;
    }
    return v;
  }();
  if (steps.empty()) return;
  static const Clock::time_point t0 = Clock::now();
  double now = std::chrono::duration<double>(Clock::now() - t0).count();
  if (getenv("PS_HOST_ANCHOR")) {
    const int64_t at = OpenAnchorTime();
    if (!at) return;
    now = std::chrono::duration<double>(Clock::now().time_since_epoch() - Clock::duration(at)).count();
  }
  while (!steps.empty() && now >= steps.front().t) {
    PS_LOG("touch", "scripted: held %u, steer %.2f", steps.front().held, double(steps.front().steer));
    SetTouchDrive(steps.front().held, steps.front().steer);
    steps.erase(steps.begin());
  }
}
#endif
}  // namespace

namespace rt {

void SetTouchDrive(uint32_t held, float steer) {
  g_steer = std::isfinite(steer) ? std::clamp(steer, -1.f, 1.f) : 0.f;
  const uint32_t before = g_held.exchange(held);
  if (const uint32_t pressed = held & ~before) {
    g_reads = 0;
    g_pressedAt = Clock::now().time_since_epoch().count();
    g_latched |= pressed;
  }
}

void TouchDrive(uint32_t user, PadState* pad) {
#ifndef __APPLE__
  Scripted();
#endif
  if (user != 0 || !pad->connected || !PlayedByTouch()) return;
  if (!Driving()) {
    g_latched = 0;
    return;
  }
  const uint32_t now = g_held.load() | g_latched.load();
  if (g_latched.load()) {
    const auto held = Clock::duration(Clock::now().time_since_epoch().count() - g_pressedAt.load());
    if (++g_reads >= 4 && held > std::chrono::milliseconds(70)) g_latched = 0;
  }
  const int launch = g_launchGas.load();
  if (now & kTouchGas) pad->rightTrigger = uint8_t(launch >= 0 ? launch : 255);
  if (now & kTouchBrake) pad->leftTrigger = 255;
  if (now & kTouchHandbrake) pad->buttons |= kPadA;
  if (now & kTouchNitrous) pad->buttons |= kPadB;
  if (now & kTouchLookBack) pad->buttons |= kPadY;
  if (now & kTouchView) pad->buttons |= kPadX;
  if (now & kTouchReset) pad->buttons |= kPadBack;
  if (now & kTouchPause) pad->buttons |= kPadStart;
  if (now & kTouchShiftUp) pad->ry = 32767;
  if (now & kTouchShiftDown) pad->ry = -32767;
  const float lx = float(pad->lx) / 32767.f + g_steer.load();
  pad->lx = int16_t(std::lround(std::clamp(lx, -1.f, 1.f) * 32767.f));
}

void SetLaunchControl(bool on) { g_launch = on; }

bool RaceGaugesUp() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_gauges.speedo && Clock::now() - g_gaugesAt <= std::chrono::milliseconds(500);
}

void SetTouchMinimap(double x, double bottom, double scale, double w, double h) {
  if (w <= 0 || h <= 0) return;
  // (units as in touch_ui.cpp: 927.5 x 521.7 for the 16:9 picture, from its middle)
  const double unit = std::max(927.5 / w, 521.7 / h);
  g_mapX = float((x - w / 2) * unit);
  g_mapBottom = float((bottom - h / 2) * unit);
  g_mapScale = float(scale);
}

DriveGauges TouchGauges() {
  std::lock_guard<std::mutex> l(g_mu);
  DriveGauges g = g_gauges;
  // (no HUD any more: the race was left)
  if (Clock::now() - g_gaugesAt > std::chrono::milliseconds(500) || !Driving() || !PlayedByTouch()) g.controls = g.speedo = false;
  return g;
}

void TouchDriveReset() {
  g_held = g_latched = 0;
  g_launchGas = -1;
  g_steer = 0;
  g_map = {};
  std::lock_guard<std::mutex> l(g_mu);
  g_gauges = {};
  g_wanted = 0;
}

}  // namespace rt

// Which parts of the HUD are shown: (hud, player).
PPC_FUNC_IMPL(__imp__sub_824B3B80);
PPC_FUNC(sub_824B3B80) {
  __imp__sub_824B3B80(ctx, base);
  // While the player looks back the game shows only a part of its own (17, there in a race too): the gauges and
  // controls stay as they were, or Look Back would be let go as soon as it is held.
  const uint64_t shown = ctx.r3.u64;
  if ((shown & Bit(kTach)) || !(shown & Bit(kLookBack))) g_wanted = shown;
  if (PlayedByTouch()) ctx.r3.u64 &= ~(Bit(kTach) | Bit(kNitrous) | Bit(kBoost));
}

// The HUD's update: (hud, player).
PPC_FUNC_IMPL(__imp__sub_824B3118);
PPC_FUNC(sub_824B3118) {
  const uint32_t hud = ctx.r3.u32, player = ctx.r4.u32;
  __imp__sub_824B3118(ctx, base);
  PlaceMinimap(hud);
  ReadGauges(hud, player);
}
