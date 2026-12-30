// Touch on the game's own screens (touch_ui.h). Title Update 2 addresses.
//
// Positions are in the menu engine's units: 927.5 x 521.7 for the 16:9 picture,
// from its middle, down is positive. With Aspect Ratio "fill" the menus keep
// that shape in the middle of the wider picture, so the units stay the same.
#include "touch_ui.h"

#include "gyro.h"
#include "touch_drive.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "rt.h"

using namespace rt;
using Clock = std::chrono::steady_clock;

namespace {
constexpr double kWidth = 927.5, kHeight = 521.7;  // the 16:9 picture

constexpr uint32_t kFEng = 0x82C32A9C;  // cFEng*; +0 the engine
constexpr uint32_t kMap = 0x82C337C8;   // the career map
constexpr uint32_t kSound = 0x82C32BE0;
constexpr uint32_t kPlaySound = 0x82449508;  // (kSound's, which: 5 down, 6 up, 7 the map's)
constexpr uint32_t kSetButton = 0x824D9A80;  // (package, button, 1): highlights it, as the stick does

// The engine's messages. The mouse's:
constexpr uint32_t kPressed = 0xF459B307, kReleased = 0x7EABCA56;
// and the controller's:
constexpr uint32_t kAccept = 0x406415E3, kLeft = 0x9120409E, kRight = 0xB5971BF1;

// FEng package: +4 next, +0xC name, +0x20 the controllers it listens to (a bit
// each), +0x28 takes input, +0x4C objects, +0x8C the highlighted button, +0xAC what the mouse can be on
// (16 bytes each: object, x, y, state), +0xB0 how many.
// Object: +4 next, +0x10 name hash, +0x18 type, +0x1C flags, +0x24 texture,
// +0x2C data, +0x3C its messages, +0x60 and +0x64 a group's objects; +0x64 a
// string's text (u16).
constexpr uint32_t kImage = 1, kString = 2, kGroup = 5;

constexpr uint32_t Hash(const char* s) {
  uint32_t h = 0xFFFFFFFF;
  for (; *s; s++) h = h * 33 + uint8_t(*s);
  return h;
}
// n of "<name><n>" (1-9), 0 if it isn't one.
uint32_t Numbered(uint32_t hash, const char* name) {
  const uint32_t n = hash - Hash(name) * 33 - '0';
  return n >= 1 && n <= 9 ? n : 0;
}

struct Point {
  float x = 0, y = 0;
};
struct Rect {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool Has(Point p) const { return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1; }
  Point Middle() const { return {(x0 + x1) / 2, (y0 + y1) / 2}; }
  Point Nearest(Point p) const {  // just inside
    const float mx = std::min(3.f, (x1 - x0) / 2), my = std::min(3.f, (y1 - y0) / 2);
    return {std::clamp(p.x, x0 + mx, x1 - mx), std::clamp(p.y, y0 + my, y1 - my)};
  }
  float Distance(Point p) const {
    return std::hypot(std::max({x0 - p.x, 0.f, p.x - x1}), std::max({y0 - p.y, 0.f, p.y - y1}));
  }
};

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
bool IsPointer(uint32_t a) { return a >= 0x40000000 && a < 0xE0000000 && !(a & 3); }

// A call into the game from one of its own functions: the registers are put back.
// `scratch`: 64 bytes of guest stack for what it writes.
struct Guest {
  PPCContext& ctx = CurrentContext();
  PPCContext saved = ctx;
  uint32_t scratch = (saved.r1.u32 - 0x200) & ~0xFu;
  Guest() { ctx.r1.u64 = scratch - 0x200; }
  ~Guest() { ctx = saved; }
  uint32_t operator()(uint32_t f, std::initializer_list<uint64_t> args) { return uint32_t(CallGuest(f, args)); }
};

// ---- taps ----

std::mutex g_mu;
struct Tap {
  Point at;
  Clock::time_point when;
};
std::deque<Tap> g_taps;
struct Drag {
  bool began = false, down = false, moved = false;  // (began: not looked at yet)
  Point start, at;
};
Drag g_drag;
constexpr auto kTapLasts = std::chrono::milliseconds(700);  // (not done later, e.g. after a load)
std::atomic<uint32_t> g_buttons{0};         // pressed for a prompt
std::atomic<int64_t> g_pressedAt{0};
std::atomic<uint32_t> g_pressReads{0};
std::atomic<bool> g_tapped{false};          // with a controller: a tap was the last thing done, not one of its buttons
std::atomic<bool> g_ownPad{false};          // no controller connected: taps have one of their own

// The game's keyboard: what the game thread found (g_mu), and what the app wants done.
GameKeyboard g_keyboard;
bool g_keyboardDone = false, g_keyboardCancel = false;
std::string g_keyboardText;

// The click being given to the engine: one step each frame.
enum class Step { None, Over, Down, Up, Away };
Step g_step = Step::None;
Point g_at;
bool g_inUpdate = false;

void Press(uint16_t button, uint8_t trigger) {
  g_pressReads = 0;
  g_pressedAt = Clock::now().time_since_epoch().count();
  g_buttons = button | uint32_t(trigger) << 16;
}

// ---- what is on the screen ----

std::string PackageName(uint32_t pkg) {
  const uint32_t n = Ld32(pkg + 0xC);
  return IsPointer(n & ~3u) || (n >= 0x82000000 && n < 0x83200000) ? reinterpret_cast<const char*>(Host(n)) : "";
}

// The object's box within the group it is in.
Rect Extents(uint32_t obj) {
  Guest call;
  StF(call.scratch, 1e9f), StF(call.scratch + 4, 1e9f);
  StF(call.scratch + 8, -1e9f), StF(call.scratch + 12, -1e9f);
  call(0x823FB7B8, {obj, call.scratch});
  Rect r{LdF(call.scratch), LdF(call.scratch + 4), LdF(call.scratch + 8), LdF(call.scratch + 12)};
  if (r.x0 > r.x1) std::swap(r.x0, r.x1);
  if (r.y0 > r.y1) std::swap(r.y0, r.y1);
  return r;
}

// Where an entry of a package's mouse list is on the screen.
Rect MouseRect(uint32_t entry) {
  const uint32_t obj = Ld32(entry);
  Rect r = Extents(obj);
  Guest call;
  StF(call.scratch, 0), StF(call.scratch + 4, 0);
  call(0x823FA990, {obj, call.scratch, call.scratch + 4});
  const float dx = LdF(entry + 4) - LdF(call.scratch), dy = LdF(entry + 8) - LdF(call.scratch + 4);
  return {r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy};
}

bool Answers(uint32_t obj, uint32_t message) {
  uint32_t r = Ld32(obj + 0x3C);
  for (int i = 0; IsPointer(r) && i < 64; i++, r = Ld32(r + 4))
    if (Ld32(r + 0xC) == message) return true;
  return false;
}

// The career map: the hub whose mouse target `obj` is. The targets are hidden on
// the console, but still follow the hubs. `row`: its row in the map's list.
uint32_t HubOf(uint32_t obj, uint32_t* row = nullptr) {
  const uint32_t map = Ld32(kMap);
  const uint32_t rows = map ? Ld32(map + 0x20) : 0;
  if (!rows || !obj) return 0;
  uint32_t r = Ld32(rows);
  for (int i = 0; r != rows && i < 64; i++, r = Ld32(r)) {
    const uint32_t list = Ld32(r + 8) + 8;
    uint32_t n = Ld32(list);
    for (int k = 0; n != list && k < 64; k++, n = Ld32(n)) {
      const uint32_t hub = Ld32(n + 8);
      if (Ld32(hub + 0x38) != obj) continue;
      if (row) *row = r;
      return hub;
    }
  }
  return 0;
}

struct Prompt {
  uint16_t button;
  uint8_t trigger;  // 1 left, 2 right
  Rect rect;
};

// The button an icon stands for (its texture has the PlayStation's name; the
// triggers and shoulders are the other way round there).
bool ButtonOf(uint32_t texture, Prompt* p) {
  switch (texture) {
    case Hash("CROSS"): p->button = kPadA; return true;
    case Hash("TRIANGLE"): p->button = kPadB; return true;
    case Hash("SQUARE"): p->button = kPadX; return true;
    case Hash("CIRCLE"): p->button = kPadY; return true;
    case Hash("START"): p->button = kPadStart; return true;
    case Hash("L1"): p->trigger = 1; return true;
    case Hash("R1"): p->trigger = 2; return true;
    case Hash("L2"): p->button = kPadLShoulder; return true;
    case Hash("R2"): p->button = kPadRShoulder; return true;
    case Hash("LS"): p->button = kPadLThumb; return true;
    case Hash("RS"): p->button = kPadRThumb; return true;
    default: return false;
  }
}

struct Text {
  std::string text;
  Rect rect;
};
struct Shown {
  std::vector<Prompt> prompts;
  std::vector<Text> texts;
  std::vector<uint32_t> objects;  // all that isn't hidden
  std::vector<std::pair<uint32_t, Rect>> boxes;  // where they are (not the groups)
  const Rect* BoxOf(uint32_t obj) const {
    for (const auto& b : boxes)
      if (b.first == obj) return &b.second;
    return nullptr;
  }
};

// What is shown of `obj` and the objects after it. A button prompt is an icon with
// the label beside it (its text, and the box behind that).
void FindShown(uint32_t obj, Point origin, int depth, Shown* out) {
  struct Placed {
    uint32_t obj;
    Rect rect;
  };
  std::vector<Placed> here;
  for (int i = 0; IsPointer(obj) && i < 1000; i++, obj = Ld32(obj + 4)) {
    const uint32_t type = Ld32(obj + 0x18), data = Ld32(obj + 0x2C);
    if ((type != kImage && type != kString && type != kGroup) || !IsPointer(data)) continue;
    if ((Ld32(obj + 0x1C) & 1) || Ld32(data + 0xC) < 64) continue;  // hidden, or (nearly) see-through
    out->objects.push_back(obj);
    if (type != kGroup) {
      const Rect e = Extents(obj);
      here.push_back({obj, {origin.x + e.x0, origin.y + e.y0, origin.x + e.x1, origin.y + e.y1}});
      out->boxes.push_back({obj, here.back().rect});
      if (const uint32_t t = type == kString ? Ld32(obj + 0x64) : 0; IsPointer(t & ~3u)) {
        std::string text;
        for (int k = 0; k < 60; k++) {
          const uint16_t c = Ld16(t + 2 * k);
          if (!c) break;
          text += c >= 32 && c < 127 ? char(c) : '?';
        }
        if (!text.empty()) out->texts.push_back({text, here.back().rect});
      }
    } else if (Ld32(obj + 0x60) && depth < 16) {
      FindShown(Ld32(obj + 0x64), {origin.x + LdF(data + 0x1C), origin.y + LdF(data + 0x20)}, depth + 1, out);
    }
  }
  for (const Placed& icon : here) {
    Prompt p{};
    if (Ld32(icon.obj + 0x18) != kImage || !ButtonOf(Ld32(icon.obj + 0x24), &p)) continue;
    p.rect = icon.rect;
    const float w = p.rect.x1 - p.rect.x0, h = p.rect.y1 - p.rect.y0, middle = (p.rect.y0 + p.rect.y1) / 2;
    if (w < 8 || h < 8 || w > 80 || h > 80) continue;
    if (p.rect.x1 < -kWidth / 2 || p.rect.x0 > kWidth / 2 || p.rect.y1 < -kHeight / 2 || p.rect.y0 > kHeight / 2) continue;
    const Rect alone = p.rect;
    for (const Placed& o : here) {
      if (o.obj == icon.obj) continue;
      const Rect& r = o.rect;
      if (r.x1 - r.x0 > 300 || r.y1 - r.y0 > h * 1.5f || std::fabs((r.y0 + r.y1) / 2 - middle) > h / 2) continue;
      if (r.x0 < alone.x0 - 16 || r.x0 > alone.x1 + 12) continue;  // (a label starts at its icon)
      p.rect.x1 = std::max(p.rect.x1, r.x1);
    }
    for (const Placed& o : here) {  // (up to the next button's icon)
      Prompt other{};
      if (Ld32(o.obj + 0x18) != kImage || !ButtonOf(Ld32(o.obj + 0x24), &other)) continue;
      if (o.rect.x0 > alone.x0 + 4 && o.rect.x0 < p.rect.x1 && o.rect.y0 < alone.y1 && o.rect.y1 > alone.y0)
        p.rect.x1 = std::max(alone.x1, o.rect.x0 - 1);
    }
    out->prompts.push_back(p);
  }
}

// Whether a screen is the one in front: it takes input, from a controller. A
// screen under a dialog listens to none. (A race's HUD never takes any.)
bool TakesInput(uint32_t pkg) {
  return Ld8(pkg + 0x28) && Ld32(pkg + 0x20) && PackageName(pkg).rfind("HUD_", 0) != 0;
}
// A movie takes a click too, to be skipped, though it listens to no controller.
bool IsMovie(uint32_t pkg) { return Ld8(pkg + 0x28) && PackageName(pkg) == "FEAnyMovie.fng"; }

// Gyro steering (gyro.h): a race is driven while a HUD is up and no screen takes input (the pause
// menu, a race's results, a dialog do). Set at each of the engine's updates.
std::atomic<bool> g_driving{false};
void NoteDriving(uint32_t engine) {
  bool hud = false, menu = false;
  for (uint32_t p = Ld32(engine + 0xE0); p && !menu; p = Ld32(p + 4)) {
    menu = TakesInput(p) || IsMovie(p);
    hud |= PackageName(p).rfind("HUD_", 0) == 0;
  }
  g_driving = hud && !menu;
}

// HoldRacePaused: START, again each second while a race is still driven (the game takes none in some
// moments, e.g. before the start).
std::atomic<bool> g_holdPaused{false};
void PauseIfHeld() {
  static Clock::time_point pressed;
  if (!g_holdPaused.load(std::memory_order_relaxed) || !g_driving.load(std::memory_order_relaxed)) return;
  if (g_buttons.load() || Clock::now() - pressed < std::chrono::seconds(1)) return;
  PS_LOG("touch", "START, to pause the race");
  pressed = Clock::now();
  g_ownPad = true;  // (as a tap: without a controller connected)
  Press(kPadStart, 0);
}

// PS_TOUCH_LOG: what a tap found.
bool Logging() {
  static const bool on = getenv("PS_TOUCH_LOG") != nullptr;
  return on;
}

constexpr float kReach = 12;  // how far beside a thing a finger still counts (about 9 points)

// What the front screens have to tap.
struct Target {
  uint32_t pkg, obj;
  Rect rect;
  bool shown;
};
struct Front : Shown {
  std::vector<uint32_t> pkgs;
  std::string names;
  std::vector<Target> targets;  // what the mouse can click
};

Front LookAtFront(uint32_t engine) {
  Front f;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4))
    if (TakesInput(p) || IsMovie(p)) f.pkgs.push_back(p), f.names += " " + PackageName(p);
  for (uint32_t p : f.pkgs) {
    FindShown(Ld32(p + 0x4C), {}, 0, &f);
    const uint32_t list = Ld32(p + 0xAC), n = IsPointer(list) ? std::min(Ld32(p + 0xB0), 256u) : 0;
    for (uint32_t i = 0; i < n; i++) {
      const uint32_t obj = Ld32(list + i * 16);
      if (!IsPointer(obj) || ((Ld32(obj + 0x1C) & 1) && !HubOf(obj))) continue;
      if (!Answers(obj, kPressed) && !Answers(obj, kReleased)) continue;
      const Rect r = MouseRect(list + i * 16);
      if (r.x1 - r.x0 > kWidth * 0.7f) continue;  // (what is behind a whole screen or page)
      f.targets.push_back({p, obj, r, std::find(f.objects.begin(), f.objects.end(), obj) != f.objects.end()});
    }
  }
  return f;
}

void LogFront(const Front& f) {
  PS_LOG("touch", " in front:%s", f.names.c_str());
  for (const Prompt& p : f.prompts)
    PS_LOG("touch", "  prompt %04X %u: %.0f, %.0f to %.0f, %.0f", p.button, p.trigger, p.rect.x0, p.rect.y0, p.rect.x1, p.rect.y1);
  for (const Target& t : f.targets)
    PS_LOG("touch", "  %08X%s%s: %.0f, %.0f to %.0f, %.0f", Ld32(t.obj + 0x10), t.shown ? "" : " (not shown)", Ld32(t.pkg + 0x8C) == t.obj ? " (highlighted)" : "",
           t.rect.x0, t.rect.y0, t.rect.x1, t.rect.y1);
  for (const Text& t : f.texts)
    if (t.rect.x0 < kWidth / 2 && t.rect.x1 > -kWidth / 2 && t.rect.y0 < kHeight / 2 && t.rect.y1 > -kHeight / 2)
      PS_LOG("touch", "  '%s' at %.0f, %.0f", t.text.c_str(), t.rect.x0, (t.rect.y0 + t.rect.y1) / 2);
  static const bool all = std::string(getenv("PS_TOUCH_LOG") ? getenv("PS_TOUCH_LOG") : "") == "2";
  for (const auto& b : f.boxes)
    if (all) PS_LOG("touch", "  box %08X: %.0f, %.0f to %.0f, %.0f", Ld32(b.first + 0x10), b.second.x0, b.second.y0, b.second.x1, b.second.y1);
  for (uint32_t p : f.pkgs)
    if (const uint32_t b = Ld32(p + 0x8C); IsPointer(b)) PS_LOG("touch", "  %s: its button is %08X", PackageName(p).c_str(), Ld32(b + 0x10));
}

// Screens that are only read, then left with A, though some have another button too
// (statistics): a race's match-up, its results, leaderboards and earnings.
bool IsReadOnly(const std::string& name) {
  for (const char* s : {"FeEventMatchup", "FePostRace", "FEPostRace", "FeOnlineLeaderboard", "FEKingFlowRewards"})
    if (name.rfind(s, 0) == 0) return true;
  return false;
}

// Whether all there is to do is go on: nothing to pick, and no button but A (or one
// button to pick, as a message's OK; but not one that waits with only a Cancel).
bool OnlyGoesOn(const Front& f) {
  const bool readOnly = f.pkgs.size() == 1 && IsReadOnly(PackageName(f.pkgs[0]));
  const Rect screen{-float(kWidth) / 2, -float(kHeight) / 2, float(kWidth) / 2, float(kHeight) / 2};
  bool a = false;
  for (const Prompt& p : f.prompts) {
    if (p.button == kPadA) a = true;
    else if (!readOnly) return false;
  }
  const Target* only = nullptr;
  for (const Target& t : f.targets) {
    if (!t.shown || !screen.Has(t.rect.Middle())) continue;
    if (only) return false;
    only = &t;
  }
  if (!only) return a;
  if (!f.prompts.empty() && !a) return false;
  if (Ld32(only->pkg + 0x8C) != only->obj) return false;
  for (const Text& t : f.texts)
    if (only->rect.Has(t.rect.Middle()) && t.text.rfind("CANCEL", 0) == 0) return false;
  return true;
}

// Whether the stick can go to an object: one of its screen's buttons (+0x90, how many +0x94).
bool IsButton(const Target& t) {
  const uint32_t list = Ld32(t.pkg + 0x90), n = IsPointer(list) ? std::min(Ld32(t.pkg + 0x94), 256u) : 0;
  for (uint32_t i = 0; i < n; i++)
    if (Ld32(list + 4 * i) == t.obj) return true;
  return false;
}

// ---- the rewards of a race day ----

// The reward cards (FEMarkerSelection.fng): the screen's list, +0x20, has the ones that can still be
// taken. List: +0x10 its items (+0 next; an item is 4 before that), +0x18 the highlighted one. Item:
// +0x10 which card. The mouse isn't in the list's own input, so it is moved here.
constexpr uint32_t kRewardCards = 0x82C32B74;  // the screen's object; +0x118 a card was taken: A goes on
constexpr uint32_t kSetListItem = 0x824225A0;  // (list, place, -1): highlights it, with its texts

bool RewardTaken(const Front& front) {
  const uint32_t screen = Ld32(kRewardCards);
  return front.pkgs.size() == 1 && PackageName(front.pkgs[0]) == "FEMarkerSelection.fng" && screen && Ld8(screen + 0x118);
}

// A tap on a reward card: the first one highlights it, the next takes it, as A does.
bool TapReward(const Target& on) {
  if (PackageName(on.pkg) != "FEMarkerSelection.fng") return false;
  const uint32_t card = Numbered(Ld32(on.obj + 0x10), "MARKER_"), screen = Ld32(kRewardCards);
  if (!card || !screen) return false;
  const uint32_t list = screen + 0x20, items = list + 0x10;
  uint32_t place = 0;
  for (uint32_t n = Ld32(items); n != items && IsPointer(n) && place < 16; n = Ld32(n), place++) {
    if (Ld32(n - 4 + 0x10) != card - 1) continue;
    if (Ld32(list + 0x18) == n - 4) {
      PS_LOG("touch", "reward %u: taken", card);
      Press(kPadA, 0);
      return true;
    }
    PS_LOG("touch", "reward %u: highlighted", card);
    Guest call;
    call(kSetListItem, {list, place, uint64_t(-1)});
    call(kPlaySound, {Ld32(kSound), 7});
    return true;
  }
  PS_LOG("touch", "reward %u: can't be taken", card);  // (it was, for winning the day)
  return true;
}

// ---- the cars to repair ----

// The list of damaged cars when leaving a race day (FEHubForcedCarRepair.fng), which has nothing for the mouse. Its
// object: +0x20 how many cars, +0x90 the highlighted one, from 1.
constexpr uint32_t kRepair = 0x82C32B7C;
constexpr uint32_t kShowRepair = 0x8243BED8;  // (screen): highlights that one, with its prices

// A tap on a car highlights it, and no more: there are two ways to repair it (A a marker, Y cash), the game doesn't ask
// again, and the first car is highlighted from the start. The prompts do it.
bool TapRepair(const Front& front, Point at) {
  const uint32_t screen = Ld32(kRepair);
  if (!screen || front.pkgs.size() != 1 || PackageName(front.pkgs[0]) != "FEHubForcedCarRepair.fng") return false;
  Rect rows[6];
  bool there[6] = {};
  for (const auto& b : front.boxes)
    for (const char* name : {"CAR_DATA_", "UNDER_HIGHLIGHT_", "DAMAGE_HEADER_"}) {
      const uint32_t row = Numbered(Ld32(b.first + 0x10), name);
      if (!row || row > std::min(Ld32(screen + 0x20), 5u)) continue;
      Rect& r = rows[row];
      const Rect& o = b.second;
      r = there[row] ? Rect{std::min(r.x0, o.x0), std::min(r.y0, o.y0), std::max(r.x1, o.x1), std::max(r.y1, o.y1)} : o;
      there[row] = true;
    }
  uint32_t row = 0;
  for (uint32_t i = 1; i <= 5; i++) {
    if (!there[i]) continue;
    if (Logging()) PS_LOG("touch", "  car %u: %.0f, %.0f to %.0f, %.0f", i, rows[i].x0, rows[i].y0, rows[i].x1, rows[i].y1);
    if (rows[i].Distance(at) <= kReach && (!row || rows[i].Distance(at) < rows[row].Distance(at))) row = i;
  }
  if (!row) return false;
  const uint32_t now = Ld32(screen + 0x90);
  PS_LOG("touch", "tap at %.0f, %.0f: car %u to repair%s", at.x, at.y, row, row == now ? ", highlighted already" : "");
  if (row == now) return true;
  St32(screen + 0x90, row);
  Guest call;
  call(kShowRepair, {screen});
  call(kPlaySound, {Ld32(kSound), row > now ? 5u : 6u});
  return true;
}

// The two reward cars (FE_SelectRewardCar.fng), which the mouse can't be on: their boxes, and the
// screen's object: +0x20 the highlighted one.
constexpr uint32_t kRewardCar = 0x82C32B78;
constexpr uint32_t kCarUp = 0x8243B500, kCarDown = 0x8243B550;  // (screen), with their sound
constexpr Rect kCarBox[2] = {{-187, -110, 195, -6}, {-187, -1, 195, 104}};

// A tap on that screen: as on a reward card. Beside the cars it does nothing (A would take one).
bool TapRewardCar(const Front& front, Point at) {
  if (front.pkgs.size() != 1 || PackageName(front.pkgs[0]) != "FE_SelectRewardCar.fng") return false;
  const uint32_t screen = Ld32(kRewardCar);
  for (uint32_t car = 0; screen && car < 2; car++) {
    if (!kCarBox[car].Has(at)) continue;
    const bool take = Ld32(screen + 0x20) == car;
    PS_LOG("touch", "reward car %u: %s", car + 1, take ? "taken" : "highlighted");
    if (take) {
      Press(kPadA, 0);
    } else {
      Guest call;
      call(car ? kCarDown : kCarUp, {screen});
    }
    return true;
  }
  PS_LOG("touch", "tap at %.0f, %.0f: beside the reward cars", at.x, at.y);
  return true;
}

// ---- the paint screens' colours ----

// One class for all of them (body, wheels, vinyls): its object, +0 its functions (+0x28: the colour goes on
// the car, +0x30: the rest that shows it), +0x14 its package, +0x20 the list of swatches (as the rewards', an item's
// picture is +0x3C), +0xCC the outline of the chosen one, +0x2E0 the hue bar: +4 the bar, +8 its marker, +0x10 most,
// +0x14 least, +0x18 value. +0x318: the stick is on the hue bar, not in the swatches.
constexpr uint32_t kColours = 0x82C3372C;
constexpr uint32_t kHueBar = 0x2E0;
constexpr uint32_t kListPlace = 0x823F73F8;                   // (list): the place of the highlighted one
constexpr uint32_t kHueMoved = 0x827B4328;                    // (bar): after its value changed: the marker, and the swatches' colours
constexpr uint32_t kSetScript = 0x823F99F8;                   // (object, script, 1)
constexpr uint32_t kScriptOn = 0x1CA7C0;  // (shown)

enum class Colour { None, Hue, Swatch };
struct Colours {
  Colour on = Colour::None;  // what the finger came down on
  float away = kReach;       // how far from it
  uint32_t screen = 0;
  Rect bar;
  std::vector<Rect> swatches;
};
Colours g_colours;

// What a finger at `at` is on, if a paint screen is in front.
Colours ColoursAt(const Front& front, Point at) {
  Colours c;
  c.screen = Ld32(kColours);
  if (!c.screen || std::find(front.pkgs.begin(), front.pkgs.end(), Ld32(c.screen + 0x14)) == front.pkgs.end()) return c;
  float& nearest = c.away;
  if (const Rect* bar = front.BoxOf(Ld32(c.screen + kHueBar + 4))) {
    c.bar = *bar;
    if (c.bar.Distance(at) < nearest) nearest = c.bar.Distance(at), c.on = Colour::Hue;
  }
  const uint32_t items = c.screen + 0x20 + 0x10;
  for (uint32_t n = Ld32(items); n != items && IsPointer(n) && c.swatches.size() < 256; n = Ld32(n)) {
    const Rect* r = front.BoxOf(Ld32(n - 4 + 0x3C));
    c.swatches.push_back(r ? *r : Rect{1e6f, 1e6f, 1e6f, 1e6f});
    if (r && r->Distance(at) < nearest) nearest = r->Distance(at), c.on = Colour::Swatch;
  }
  return c;
}

// The colour under the finger is chosen, as by the stick there.
void SetColour(const Colours& c, Point at, bool began) {
  const uint32_t list = c.screen + 0x20, bar = c.screen + kHueBar;
  Guest call;
  const uint32_t was = call(kListPlace, {list});
  uint32_t place = was;
  if (c.on == Colour::Hue) {
    const float least = LdF(bar + 0x14), most = LdF(bar + 0x10);
    const float part = std::clamp((at.x - c.bar.x0) / std::max(c.bar.x1 - c.bar.x0, 1.f), 0.f, 1.f);
    const float to = std::round(least + part * (most - least));
    if (!(most > least) || to == std::round(LdF(bar + 0x18))) return;
    StF(bar + 0x18, to);
    call(kHueMoved, {bar});
  } else {
    float nearest = 1e9f;
    for (uint32_t i = 0; i < c.swatches.size(); i++)
      if (const float d = c.swatches[i].Distance(at); d < nearest) nearest = d, place = i;
  }
  const bool onBar = Ld8(c.screen + 0x318);
  if (onBar) {  // the stick was on the hue bar: back to the swatches, as with Down there
    St8(c.screen + 0x318, 0);
    call(kSetScript, {Ld32(c.screen + 0xCC), kScriptOn, 1});
  }
  if (c.on == Colour::Hue && began) call(kSetScript, {Ld32(bar + 8), kScriptOn, 1});  // (its marker: seen as well as the swatch's)
  if (c.on == Colour::Swatch && place == was && !onBar) return;
  call(kSetListItem, {list, place, uint64_t(-1)});
  if (began || c.on == Colour::Swatch) call(kPlaySound, {Ld32(kSound), 7});
  call(Ld32(Ld32(c.screen) + 0x28), {c.screen});
  call(Ld32(Ld32(c.screen) + 0x30), {c.screen});
  if (Logging()) PS_LOG("touch", "  colour: hue %.0f, swatch %u of %u", LdF(bar + 0x18), place, uint32_t(c.swatches.size()));
}

// ---- Transform Vinyl, Transform Decal ----

// Its object: +0x14 its package, +0x24 the side of the car the camera is on (set by kSideOf; 0 left, 1 right, 3 and 4
// behind and in front), +0x28 the tab (move, scale, rotate, skew), +0x34 the vinyl, +0x55 how many tabs (vinyls have 3: no
// skew, and one size), +0x38 the garage's camera (+0x30 what
// moves it: +0xB0 tilt, +0xB4 turn in degrees, +0xB8 distance, +0xBC roll, +0xC0 angle of view, +0xA0 is 0 while it goes
// somewhere by itself). The vinyl: +0x24 s16 across the car from the middle of its roof (right positive), +0x26 s16 along
// it (back positive), +0x28 u8 turn, +0x29 and +0x2A u8 sizes, +0x2B skew (7 bits, a full circle: edge-on at 32
// and 96), +0xBC u8 Mirror On: a copy is on the car's other side.
constexpr uint32_t kTransform = 0x82C33728;
constexpr uint32_t kTransformInput = 0x82770478;  // (screen, message, object, pads, 0): a direction is one step that way
constexpr uint32_t kShowTab = 0x82770988;         // (screen, tab)
constexpr uint32_t kSideOf = 0x82770920;          // (screen): works out +0x24
// Where things are from the point the camera turns around, fitted to 11 places of a decal on a 240SX, seen from
// all sides (14 units off on average, a decal being 70 wide). The car stands a bit askew.
constexpr float kStepMetres = 0.0108f, kAlong = -0.21f, kAside = 0.23f, kHalfRoof = 0.74f, kRoof = 0.48f, kAskew = -10.7f, kLens = 0.7f;
constexpr uint32_t kTabParts[3][4] = {{0x700CCDB9, 0xC3EB496A, 0xE3F1D2B1, 0x874EF2BC},
                                      {0x2A34D81B, 0xD76A21AC, 0x92911E13, 0x5974E8BE},
                                      {0x6AEEBC0C, 0xDDE0661D, 0x936D3E04, 0x673C662F}};

// What a step changes (sub_82777A50): 0 across, 1 along, 2 its turn (256 a circle, clockwise), 3 its skew (the side
// that is up leans clockwise, 128 a circle), 5 and 6 its sizes.
int g_what = -1, g_steps = 0;  // by a finger: the next step is this instead
struct Turn { float dx = 0, dy = 0; } g_turn;  // two fingers, since the last frame (g_mu)

struct Transform {
  uint32_t screen = 0;
  bool going = false;
  bool copy = false;  // the finger is on the mirrored one: across, turn and skew are the other way round
  Point last;
  float x = 0, y = 0;        // what is left of the movement, less than a step
  float wide = 1, tall = 1;  // which side of its middle the finger started on (1: right, above)
  Point start, out;          // which way makes it larger (0: not known yet)
};
Transform g_transform;

uint32_t TransformInFront(const Front& front) {
  const uint32_t s = Ld32(kTransform);
  return s && std::find(front.pkgs.begin(), front.pkgs.end(), Ld32(s + 0x14)) != front.pkgs.end() ? s : 0;
}

struct View { float turn = 0, tilt = 0, roll = 0, away = 4.65f, size = 1; };  // size: units on the screen for a metre at a metre
uint32_t CameraOf(uint32_t screen) {
  const uint32_t c = Ld32(screen + 0x38);
  return c ? Ld32(c + 0x30) : 0;
}
View ViewOf(uint32_t screen) {
  View v;
  constexpr float kRad = 3.14159265f / 180;
  if (const uint32_t c = CameraOf(screen)) {
    v.tilt = (LdF(c + 0xB0) - 90) * kRad;
    v.turn = (LdF(c + 0xB4) + kAskew) * kRad;
    v.roll = LdF(c + 0xBC) * kRad;
    v.away = LdF(c + 0xB8);
    v.size = kLens * kWidth / 2 / std::tan(std::clamp(LdF(c + 0xC0), 10.f, 120.f) / 2 * kRad);
  }
  return v;
}

// Which way makes it larger: away from its middle. From close to that, the way the finger goes.
float Outwards(float start, float middle, float now) {
  const float d = std::fabs(start - middle) >= 24 ? start - middle : now - start;
  return std::fabs(d) < 4 ? 0.f : std::copysign(1.f, d);
}

// About where the middle of the vinyl is on the screen. Good enough for what it is for: which way is outwards.
Point MiddleOf(float x, float y, const View& v) {
  const float across = x * kStepMetres, along = -y * kStepMetres + kAlong;
  const float out = std::min(std::fabs(across), kHalfRoof), down = std::fabs(across) - out;
  const float side = std::copysign(out + std::min(down, 0.25f), across) + kAside, up = kRoof - down * 0.95f;
  const float s = std::sin(v.turn), c = std::cos(v.turn), ts = std::sin(v.tilt), tc = std::cos(v.tilt);
  const float right = side * c - along * s;                 // (to the right on the screen)
  const float near_ = -along * c - side * s;                // (towards the camera, level)
  const float depth = std::max(v.away - near_ * tc - up * ts, 1.f);
  const float sx = v.size * right / depth, sy = -v.size * (up * tc - near_ * ts) / depth;
  return {sx * std::cos(v.roll) - sy * std::sin(v.roll), sy * std::cos(v.roll) + sx * std::sin(v.roll)};
}

Point MiddleOf(uint32_t vinyl, const View& v, bool copy) {
  const float x = int16_t(Ld16(vinyl + 0x24));
  return MiddleOf(copy ? -x : x, int16_t(Ld16(vinyl + 0x26)), v);
}

// With Mirror On: whether the copy is the one meant. From the car's side the one there, else the one closer to the finger.
bool OnCopy(uint32_t vinyl, const View& v, Point at) {
  if (!Ld8(vinyl + 0xBC)) return false;
  const float x = int16_t(Ld16(vinyl + 0x24)), side = -std::sin(v.turn);  // (1: the car's right side is towards the camera)
  if (std::fabs(side) > 0.6f && std::fabs(x) * kStepMetres > kHalfRoof) return x * side < 0;
  const Point a = MiddleOf(vinyl, v, false), b = MiddleOf(vinyl, v, true);
  return std::hypot(at.x - b.x, at.y - b.y) < std::hypot(at.x - a.x, at.y - a.y);
}

// Many steps in one go, as a step of the stick to the game: its sound and its quick preview are the same.
void Change(uint32_t screen, int what, int steps) {
  if (!steps) return;
  g_what = what, g_steps = steps;
  Guest call;
  call(kTransformInput, {screen, kRight, 0, 0, 0});
  g_what = -1;
}

int Whole(float& left) {
  const int n = int(left);
  left -= n;
  return n;
}

void TransformTo(Transform& t, Point at) {
  const uint32_t screen = t.screen, vinyl = Ld32(screen + 0x34), tab = Ld32(screen + 0x28);
  const float dx = at.x - t.last.x, dy = at.y - t.last.y;
  const Point from = std::exchange(t.last, at);
  if (!vinyl) return;
  const View view = ViewOf(screen);
  const Point middle = MiddleOf(vinyl, view, t.copy);
  const int way = t.copy ? -1 : 1;
  const float step = std::max(view.size * kStepMetres / std::max(view.away - 0.8f, 1.f), 0.5f);  // (on the near side of the car)
  int a = 0, b = 0;
  if (tab == 0) {
    // As many steps across and along the car as bring it there on the screen. Where those hardly show (into the
    // picture), not without end. The hood and the rear slope towards the camera: seen as from a bit higher.
    const float x = way * int16_t(Ld16(vinyl + 0x24)), y = int16_t(Ld16(vinyl + 0x26));
    View v = view;
    if (std::fabs(x) * kStepMetres < kHalfRoof) v.tilt += 0.25f;
    const Point x0 = MiddleOf(x - 4, y, v), x1 = MiddleOf(x + 4, y, v), y0 = MiddleOf(x, y - 4, v), y1 = MiddleOf(x, y + 4, v);
    const float xx = (x1.x - x0.x) / 8, xy = (x1.y - x0.y) / 8, yx = (y1.x - y0.x) / 8, yy = (y1.y - y0.y) / 8;
    const float p = xx * xx + xy * xy + 0.2f, q = xx * yx + xy * yy, r = yx * yx + yy * yy + 0.2f, det = p * r - q * q;
    const float u = xx * dx + xy * dy, w = yx * dx + yy * dy;
    t.x += (r * u - q * w) / det, t.y += (p * w - q * u) / det;
    Change(screen, 0, way * (a = Whole(t.x)));
    Change(screen, 1, b = Whole(t.y));
  } else if (tab == 1 && Ld8(screen + 0x55) < 4) {  // one size for both ways
    if (!t.out.x && !t.out.y) {
      Point o = {t.start.x - middle.x, t.start.y - middle.y};
      if (std::hypot(o.x, o.y) < 24) o = {at.x - t.start.x, at.y - t.start.y};
      if (const float d = std::hypot(o.x, o.y)) t.out = {o.x / d, o.y / d};
    }
    t.x += (dx * t.out.x + dy * t.out.y) / step;
    Change(screen, 6, a = Whole(t.x));
  } else if (tab == 1) {
    if (!t.out.x) t.out.x = Outwards(t.start.x, middle.x, at.x);
    if (!t.out.y) t.out.y = Outwards(t.start.y, middle.y, at.y);
    t.x += dx * t.out.x / step, t.y += dy * t.out.y / step;
    Guest call;
    call(kSideOf, {screen});
    const bool ends = Ld32(screen + 0x24) >= 3;  // (from behind or in front the two are the other way round)
    Change(screen, ends ? 5 : 6, a = Whole(t.x));
    Change(screen, ends ? 6 : 5, b = Whole(t.y));
  } else if (tab == 2) {  // around its middle; close to that, sideways
    const float ax = from.x - middle.x, ay = from.y - middle.y, bx = at.x - middle.x, by = at.y - middle.y;
    if (std::min(std::hypot(ax, ay), std::hypot(bx, by)) > 40) t.x += std::atan2(ax * by - ay * bx, ax * bx + ay * by) * 128 / 3.14159265f;
    else t.x += dx / 3;
    Change(screen, 2, way * (a = Whole(t.x)));
  } else {
    // The side the finger is on goes with it, up and down or sideways. One of the vinyl's two directions leans then,
    // the other stays: the skew leans the one that is up, for the other the vinyl is turned under it.
    constexpr float kUnits = 4;
    t.x += dx * t.tall / kUnits, t.y += dy * t.wide / kUnits;
    a = Whole(t.x), b = Whole(t.y);
    const float up = way * (Ld8(vinyl + 0x28) * 3.14159265f / 128 + (Ld8(vinyl + 0x2B) & 127) * 3.14159265f / 64) - view.turn;
    const bool lying = std::fabs(std::cos(up)) < 0.7071f;
    const int lean = lying ? b : a, other = lying ? a : b;
    const uint8_t was = Ld8(vinyl + 0x2B);
    Change(screen, 3, way * (lean - other));
    if (lean == other || Ld8(vinyl + 0x2B) != was) Change(screen, 2, way * 2 * other);  // (some can't be skewed)
  }
  if (Logging() && (a || b))
    PS_LOG("touch", "  vinyl%s: tab %u, %d, %d, middle at %.0f, %.0f: %08X %08X", t.copy ? " (copy)" : "", tab, a, b, middle.x, middle.y, Ld32(vinyl + 0x24), Ld32(vinyl + 0x28));
}

void TransformFrame(uint32_t engine, const Drag& d) {
  Turn turn;
  {
    std::lock_guard<std::mutex> l(g_mu);
    std::swap(turn, g_turn);
  }
  if (!Ld32(kTransform)) return void(g_transform = {});
  if (d.began) {
    g_transform = {};
    g_transform.start = d.start;
    if (const uint32_t s = TransformInFront(LookAtFront(engine))) {
      g_transform.screen = s;
      if (const uint32_t vinyl = Ld32(s + 0x34)) {
        const View view = ViewOf(s);
        g_transform.copy = OnCopy(vinyl, view, d.start);
        const Point m = MiddleOf(vinyl, view, g_transform.copy);
        if (d.start.x < m.x - 12) g_transform.wide = -1;
        if (d.start.y > m.y + 12) g_transform.tall = -1;
      }
    }
  }
  Transform& t = g_transform;
  if (t.screen && t.screen == Ld32(kTransform)) {
    if (d.moved && !t.going) t.going = true, t.last = d.at;  // (what the finger needed to become a drag isn't taken)
    else if (d.moved) TransformTo(t, d.at);
    if (!d.down) t = {};
  }
  if ((turn.dx || turn.dy) && TransformInFront(LookAtFront(engine))) {
    const uint32_t c = CameraOf(Ld32(kTransform));
    if (!c || !Ld32(c + 0xA0)) return;
    StF(c + 0xB4, std::fmod(LdF(c + 0xB4) + turn.dx * 0.25f + 720, 360.f));
    StF(c + 0xB0, std::clamp(LdF(c + 0xB0) + turn.dy * 0.15f, 90.f, 125.f));
  }
}

// A tap on Move, Scale, Rotate or Skew.
bool TapTransform(const Front& front, Point at) {
  const uint32_t screen = TransformInFront(front);
  if (!screen) return false;
  for (uint32_t tab = 0; tab < std::min<uint32_t>(Ld8(screen + 0x55), 4); tab++)
    for (const auto& part : kTabParts)
      for (const auto& b : front.boxes) {
        if (Ld32(b.first + 0x10) != part[tab] || !b.second.Has(at)) continue;
        PS_LOG("touch", "tap at %.0f, %.0f: tab %u", at.x, at.y, tab);
        if (Ld32(screen + 0x28) == tab) return true;
        St32(screen + 0x28, tab);
        Guest call;
        call(kPlaySound, {Ld32(kSound), 8});
        call(kShowTab, {screen, tab});
        return true;
      }
  return false;
}

// ---- screens whose rows ignore the mouse ----

// A screen's object: its package +0x40, there +0x1C; +0 its functions (+4: takes a message, as from the
// controller). Those with a list have it at +0x20 (as the rewards' above; +0x1C the first row that is shown).
// The rest of the race day and garage screens keep what is highlighted in the state manager in charge: the
// last one of a chain ([82C32AA0], +0xB0 the next), +0 its functions, +4 which part of the screen it is at.
constexpr uint32_t kUp = 0x72619778, kDown = 0x911C0A4B, kBack = 0x911AB364;
constexpr uint32_t kManager = 0x82C32AA0;
constexpr uint32_t kTuneStep = 0x82068BCC;  // (a step of a tuning slider)
constexpr uint32_t kRaceDayManager = 0x820D80C0, kEventsManager = 0x820D8280;  // (their functions)

bool g_mute = false;  // several steps at once: only one is heard

uint32_t ScreenOf(uint32_t pkg) {
  const uint32_t w = Ld32(pkg + 0x40), s = IsPointer(w) ? Ld32(w + 0x1C) : 0;
  return IsPointer(s) ? s : 0;
}
uint32_t ManagerInCharge() {
  uint32_t m = Ld32(kManager);
  for (int i = 0; i < 16 && IsPointer(Ld32(m + 0xB0)); i++) m = Ld32(m + 0xB0);
  return m;
}
void Send(uint32_t screen, uint32_t message) {
  Guest call;
  call(Ld32(Ld32(screen) + 4), {screen, message, 0, 1, 0});
}
void Play(uint32_t sound) {
  Guest call;
  call(kPlaySound, {Ld32(kSound), sound});
}

// The stick's steps up and down (or left and right) that bring the highlight from place() to `to`. Whether it got there.
template <class Place>
bool Walk(uint32_t screen, int to, Place place, bool sideways = false, bool heard = true) {
  const int from = place();
  if (from == to) return true;
  int at = from;
  g_mute = true;
  for (int i = 0; i < 128 && at != to && (at < to) == (from < to); i++) {
    Send(screen, at < to ? (sideways ? kRight : kDown) : (sideways ? kLeft : kUp));
    const int now = place();
    if (now == at) break;
    at = now;
  }
  g_mute = false;
  if (heard && at != from) Play(sideways ? (at > from ? 8 : 7) : at > from ? 5 : 6);
  return at == to;
}

struct Row {
  int n = -1;  // from 0
  Rect rect;
};
// The one of `n` things under the finger whose names' hashes follow each other.
Row RowAt(const Front& front, Point at, uint32_t first, int n, float reach = 4) {
  Row best;
  for (const Target& t : front.targets) {
    const uint32_t i = Ld32(t.obj + 0x10) - first;
    if (i >= uint32_t(n) || !t.shown) continue;
    if (const float d = t.rect.Distance(at); d <= reach) reach = d, best = {int(i), t.rect};
  }
  return best;
}

// The screens with a list: how many rows are shown and the first one's name. With sliders: their arrows' names.
struct ListScreen {
  const char* name;
  int shown;
  uint32_t row, less, more;
};
constexpr ListScreen kLists[] = {
    {"FECustomizePart_LIST.fng", 4, 0x6FFD57C5, 0, 0},
    {"FE_Autosculpt.fng", 3, 0xF85A401D, 0x7BCD6704, 0x7C51B6D7},
    {"FECustomization_TUNING.fng", 4, 0, 0x7BCD6704, 0x7C51B6D7},
    {"FEVinylsLayerList.fng", 6, 0x6FFD57C5, 0, 0},
};

struct List {
  const ListScreen* kind = nullptr;
  uint32_t pkg = 0, screen = 0;
  uint32_t list() const { return screen + 0x20; }
  int first() const { return int(Ld32(list() + 0x1C)); }
  int count() const {
    int n = 0;
    for (uint32_t i = Ld32(list() + 0x10); i != list() + 0x10 && IsPointer(i) && n < 1000; i = Ld32(i)) n++;
    return n;
  }
  int place() const {
    Guest call;
    return int(call(kListPlace, {list()}));
  }
  uint32_t item(int n) const {
    uint32_t i = Ld32(list() + 0x10);
    for (; n > 0 && i != list() + 0x10 && IsPointer(i); n--) i = Ld32(i);
    return i != list() + 0x10 && IsPointer(i) ? i - 4 : 0;
  }
  bool WalkTo(int n, bool heard = true) const {
    return Walk(screen, n, [this] { return place(); }, false, heard);
  }
};

List ListInFront(const Front& front) {
  if (front.pkgs.size() != 1) return {};
  const std::string name = PackageName(front.pkgs[0]);
  for (const ListScreen& l : kLists)
    if (name == l.name)
      if (const uint32_t s = ScreenOf(front.pkgs[0])) return {&l, front.pkgs[0], s};
  return {};
}

// The box of each row that is shown. (Tuning has none of its own: around its arrows. The vinyls' layers have, but not for
// the mouse.)
Rect RowOf(const Front& front, const List& l, int row) {
  Rect less{}, more{};
  for (const Target& t : front.targets) {
    const uint32_t name = Ld32(t.obj + 0x10);
    if (!t.shown) continue;
    if (l.kind->row && name == l.kind->row + row) return t.rect;
    if (l.kind->less && name == l.kind->less + row) less = t.rect;
    if (l.kind->more && name == l.kind->more + row) more = t.rect;
  }
  for (const auto& b : front.boxes)
    if (l.kind->row && Ld32(b.first + 0x10) == l.kind->row + row) return b.second;
  if (l.kind->row || !(less.x1 > less.x0) || !(more.x1 > more.x0)) return {1e6f, 1e6f, 1e6f, 1e6f};
  return {less.x0 - 142, less.y0 - 23, more.x1 + 146, more.y1 + 8};
}
int RowAt(const Front& front, const List& l, Point at) {
  for (int i = 0; i < l.kind->shown && l.first() + i < l.count(); i++)
    if (RowOf(front, l, i).Has(at)) return l.first() + i;
  return -1;
}

// A row's slider: item +0x18. +0x28 and +0x2C its arrows, +0x30 its bar, +0x84 u8 whether it can be changed, +0xB8 most,
// +0xBC least, +0xC4 value, +0xE8 and +0xEC Autosculpt's steps (held, one press).
uint32_t SliderOf(const List& l, int n) {
  if (!l.kind->less) return 0;
  const uint32_t item = l.item(n), s = item ? Ld32(item + 0x18) : 0;
  return IsPointer(s) ? s : 0;
}

// The finger on a bar: the value is put a step beside what is wanted, and the stick does the rest (see SetSlider).
void SetBar(const List& l, uint32_t slider, const Rect& bar, float x) {
  if (!Ld8(slider + 0x84)) return;
  const float part = std::clamp((x - bar.x0) / std::max(bar.x1 - bar.x0, 1.f), 0.f, 1.f);
  if (l.kind->row) {  // Autosculpt
    const float most = LdF(slider + 0xB8), least = LdF(slider + 0xBC), step = LdF(slider + 0xEC), now = LdF(slider + 0xC4);
    if (!(step > 0) || !(most > least)) return;
    const float to = std::clamp(least + std::round(part * (most - least) / step) * step, least, most);
    if (std::fabs(to - now) < step / 2) return;
    const float held = LdF(slider + 0xE8);
    StF(slider + 0xE8, step);
    StF(slider + 0xC4, to > now ? to - step : to + step);
    Send(l.screen, to > now ? kRight : kLeft);
    StF(slider + 0xE8, held);
    if (Logging()) PS_LOG("touch", "  slider %.2f to %.2f: %.2f", now, to, LdF(slider + 0xC4));
    return;
  }
  // Tuning: its value is where its marker is (+0x44, its data's +0x1C) from the bar's middle, +0x114 to each end; it goes
  // from +0x118 to +0x11C, which is about -1 to 1.
  const uint32_t marker = Ld32(slider + 0x44), data = IsPointer(marker) ? Ld32(marker + 0x2C) : 0;
  const float wide = LdF(slider + 0x114), least = LdF(slider + 0x118), most = LdF(slider + 0x11C), step = LdF(kTuneStep);
  if (!IsPointer(data) || !(wide > 0) || !(most > least) || !(step > 0)) return;
  const float now = LdF(data + 0x1C) / wide, to = std::clamp(std::round((x - bar.Middle().x) / wide / step) * step, least, most);
  if (std::fabs(to - now) < step / 2) return;
  StF(data + 0x1C, (to > now ? to - step : to + step) * wide);
  Send(l.screen, to > now ? kRight : kLeft);
  if (Logging()) PS_LOG("touch", "  tuning %.3f to %.3f: %.3f", now, to, LdF(data + 0x1C) / wide);
}

// A finger on such a screen that moves: a bar's value, or the list goes along with it.
struct ListDrag {
  uint32_t screen = 0, slider = 0;
  Rect bar;
  float y = 0, high = 0;  // (a row's height)
  int first = 0;
};
ListDrag g_listDrag;

// The bar of a row's slider, if the finger is on it: x1 is over x0 then. (Tuning's: from arrow to arrow.)
Rect BarAt(const Front& front, const List& l, int n, Point at) {
  const uint32_t slider = SliderOf(l, n), row = uint32_t(n - l.first());
  if (!slider) return {};
  Rect bar{};
  if (l.kind->row) {
    if (const Rect* r = front.BoxOf(Ld32(slider + 0x30))) bar = *r;
  } else {
    for (const Target& t : front.targets) {
      const uint32_t name = Ld32(t.obj + 0x10);
      if (t.shown && name == l.kind->less + row) bar.x0 = t.rect.x1, bar.y0 = t.rect.y0, bar.y1 = t.rect.y1;
      if (t.shown && name == l.kind->more + row) bar.x1 = t.rect.x0;
    }
  }
  if (at.x < bar.x0 - 2 || at.x > bar.x1 + 2 || std::fabs(at.y - bar.Middle().y) > 14) return {};
  return bar;
}

void ListDragFrame(uint32_t engine, const Drag& d) {
  if (!d.began && !g_listDrag.screen) return;
  const Front front = LookAtFront(engine);
  const List l = ListInFront(front);
  if (d.began) {
    g_listDrag = {};
    const int n = l.screen ? RowAt(front, l, d.start) : -1;
    if (n < 0) return;
    const Rect row = RowOf(front, l, 0);
    g_listDrag = {l.screen, 0, {}, d.start.y, row.y1 - row.y0, l.first()};
    if (l.kind->shown > 1 && l.count() > 1) g_listDrag.high = std::max(RowOf(front, l, 1).y0 - row.y0, 10.f);
    if (const Rect bar = BarAt(front, l, n, d.start); bar.x1 > bar.x0) {
      g_listDrag.slider = SliderOf(l, n), g_listDrag.bar = bar;
      l.WalkTo(n);
    }
    PS_LOG("touch", "drag from %.0f, %.0f: %s", d.start.x, d.start.y, g_listDrag.slider ? "a slider" : "a list");
  }
  if (!l.screen || l.screen != g_listDrag.screen) return void(g_listDrag = {});
  if (g_listDrag.slider) {
    if ((d.began || d.moved) && SliderOf(l, l.place()) == g_listDrag.slider) SetBar(l, g_listDrag.slider, g_listDrag.bar, d.at.x);
  } else if (d.moved) {
    // The row that comes into view gets the highlight: the list only moves with that.
    const int last = std::max(l.count() - l.kind->shown, 0);
    const int to = std::clamp(g_listDrag.first + int(std::lround((g_listDrag.y - d.at.y) / g_listDrag.high)), 0, last);
    const int was = l.first();
    if (to != was) l.WalkTo(to > was ? to + l.kind->shown - 1 : to);
  }
  if (!d.down) g_listDrag = {};
}

bool TapList(const Front& front, Point at) {
  const List l = ListInFront(front);
  if (!l.screen) return false;
  const int n = RowAt(front, l, at);
  if (n < 0) return false;
  const bool there = l.place() == n;
  PS_LOG("touch", "tap at %.0f, %.0f: row %d of %d%s", at.x, at.y, n + 1, l.count(), there ? ", highlighted already" : "");
  const uint32_t slider = SliderOf(l, n);
  if (!l.kind->less) {
    if (there) Press(kPadA, 0);
    else l.WalkTo(n);
    return true;
  }
  if (!l.WalkTo(n) || !slider || !Ld8(slider + 0x84)) return true;
  // Its arrows and its bar right away. Beside them only the highlight: A is for all the sliders there.
  const int row = n - l.first();
  if (RowAt(front, at, l.kind->less + row, 1, 8).n == 0) Send(l.screen, kLeft);
  else if (RowAt(front, at, l.kind->more + row, 1, 8).n == 0) Send(l.screen, kRight);
  else if (const Rect bar = BarAt(front, l, n, at); bar.x1 > bar.x0) SetBar(l, slider, bar, at.x);
  return true;
}

// The garage's blueprints (FECarsBlueprints.fng). Its object: +0x134 the highlighted one, +0x138 u8 the menu beside it is
// open, +0x13C what is highlighted there.
bool TapBlueprint(const Front& front, Point at) {
  if (front.pkgs.size() != 1 || PackageName(front.pkgs[0]) != "FECarsBlueprints.fng") return false;
  const uint32_t s = ScreenOf(front.pkgs[0]);
  if (!s) return false;
  const bool open = Ld8(s + 0x138);
  if (const Row option = RowAt(front, at, 0x9E072202, 5); open && option.n >= 0) {
    PS_LOG("touch", "tap at %.0f, %.0f: option %d of the blueprint", at.x, at.y, option.n + 1);
    if (int(Ld32(s + 0x13C)) == option.n) Press(kPadA, 0);
    else Walk(s, option.n, [s] { return int(Ld32(s + 0x13C)); });
    return true;
  }
  const Row row = RowAt(front, at, 0x12FD91F1, 3);
  if (row.n < 0) return false;
  const bool there = int(Ld32(s + 0x134)) == row.n;
  PS_LOG("touch", "tap at %.0f, %.0f: blueprint %d%s", at.x, at.y, row.n + 1, there ? ", highlighted already" : "");
  if (open) Send(s, kBack);
  else if (there) return Press(kPadA, 0), true;
  if (!there && !Ld8(s + 0x138)) Walk(s, row.n, [s] { return int(Ld32(s + 0x134)); });
  return true;
}

// Create Race Day (FE_RaceDayCreation.fng). Its manager: +4 1 the slot, 2 the settings, 3 Define Race Events; +0x698 u8
// which of the five slots, each 0x128 long: +0x130 u8 the highlighted setting, +0x131 u8 there is a race day in it.
bool TapRaceDay(const Front& front, Point at) {
  if (front.pkgs.size() != 1 || PackageName(front.pkgs[0]) != "FE_RaceDayCreation.fng") return false;
  const uint32_t s = ScreenOf(front.pkgs[0]), m = ManagerInCharge();
  if (!s || !m || Ld32(m) != kRaceDayManager) return false;
  const auto slot = [m] { return int(Ld8(m + 0x698)); };
  const auto place = [m, slot] {
    const uint32_t part = Ld32(m + 4);
    return part == 1 ? 0 : part == 2 ? 1 + Ld8(m + slot() * 0x128 + 0x130) : 5;
  };
  constexpr uint32_t kSlots[5] = {0x6AB4CE3A, 0x6AC6E6BB, 0x6AD8FF3C, 0x6AEB17BD, 0x6AFD303E};
  int to = -1, way = 0, wanted = -1;
  if (RowAt(front, at, 0x209B751F, 1, 8).n == 0) to = 0, way = 1;
  else if (RowAt(front, at, 0xB54D454F, 1, 8).n == 0) to = 0, way = -1;
  else if (RowAt(front, at, 0x321D4174, 1).n == 0) to = 0;
  else if (RowAt(front, at, 0xF4051583, 1).n == 0) to = 5;
  for (int i = 0; to < 0 && i < 5; i++)
    if (RowAt(front, at, kSlots[i], 1, 2).n == 0) to = 0, wanted = i;
  for (int i = 0; to < 0 && i < 4; i++) {
    if (RowAt(front, at, 0x39550BE5 + i, 1, 6).n == 0) to = 1 + i, way = 1;
    else if (RowAt(front, at, 0x2200B752 + i, 1, 6).n == 0) to = 1 + i, way = -1;
    else if (const Row r = RowAt(front, {std::max(at.x, 0.f), at.y}, 0x3410299B + i, 1); r.n == 0 && at.x > -295) to = 1 + i;  // (its name is left of it)
  }
  if (to < 0) return false;
  const bool there = place() == to && (wanted < 0 || wanted == slot());
  PS_LOG("touch", "tap at %.0f, %.0f: race day, row %d%s%s", at.x, at.y, to, way > 0 ? ", more" : way < 0 ? ", less" : "", there ? ", highlighted already" : "");
  if (there && !way) {
    if (!Ld8(m + slot() * 0x128 + 0x131)) Press(kPadA, 0);  // (A deletes the race day of a slot that has one: only with its prompt)
    return true;
  }
  if (!Walk(s, to, place, false, !way && wanted < 0)) return true;
  if (wanted >= 0) {
    if (!Walk(s, wanted, slot, true)) return true;
  } else if (way) {
    Send(s, way > 0 ? kRight : kLeft);
  }
  return true;
}

// Define Race Events (FE_RaceDayDefineEvents_New.fng). Its manager: +4 2 the list of events, 8 or 9 Save Race Day, and
// while one is changed 3 its mode, 4 its type, 5 the track, 6 the laps. What +0xC4 points to: +0x124 u8 the highlighted
// event, +0x125 u8 how many there are (after them: Add Event). Event n's mode: +0x118 + 4n, u8.
bool TapEvents(const Front& front, Point at) {
  if (front.pkgs.size() != 1 || PackageName(front.pkgs[0]) != "FE_RaceDayDefineEvents_New.fng") return false;
  const uint32_t s = ScreenOf(front.pkgs[0]), m = ManagerInCharge();
  if (!s || !m || Ld32(m) != kEventsManager || !IsPointer(Ld32(m + 0xC4))) return false;
  const auto part = [m] { return int(Ld32(m + 4)); };
  const auto event = [m] { return int(Ld8(Ld32(m + 0xC4) + 0x124)); };
  const auto changing = [part] { return part() >= 3 && part() <= 6; };
  constexpr int kSave = 8;
  if (const Row row = RowAt(front, at, 0x2575EF5B, kSave + 1); row.n >= 0) {
    const bool taken = changing();
    const int was = event();
    PS_LOG("touch", "tap at %.0f, %.0f: event %d%s", at.x, at.y, row.n + 1, taken ? ", another was being changed" : "");
    if (taken) Send(s, kAccept);  // (what was being changed is taken, as with the game's options)
    if (changing() || (taken && row.n == was)) return true;
    const auto place = [part, event] { return part() == 2 ? event() : kSave; };
    if (!taken && place() == row.n) return Press(kPadA, 0), true;
    Walk(s, row.n, place);
    return true;
  }
  int to = -1, way = 0, mode = -1;
  constexpr Rect kModes = {11, -147, 288, -90};  // (four pictures, not the mouse's)
  if (kModes.Has(at)) to = 3, mode = std::clamp(int((at.x - kModes.x0) * 4 / (kModes.x1 - kModes.x0)), 0, 3);
  for (int i = 0; to < 0 && i < 3; i++) {
    if (RowAt(front, at, 0x39550BE5 + i, 1, 6).n == 0) to = 4 + i, way = 1;
    else if (RowAt(front, at, 0x2200B752 + i, 1, 6).n == 0) to = 4 + i, way = -1;
    else if (RowAt(front, at, 0x3410299B + i, 1).n == 0) to = 4 + i;
  }
  if (to < 0) return false;
  bool shown = false;  // (its arrows are only there with it)
  for (const Target& t : front.targets) shown |= t.shown && Ld32(t.obj + 0x10) == 0x39550BE5;
  if (!shown) return false;
  const auto now = [m, event] { return int(Ld8(m + 0x118 + 4 * event())); };
  const bool there = part() == to && (mode < 0 || mode == now());
  PS_LOG("touch", "tap at %.0f, %.0f: event's row %d%s%s", at.x, at.y, to - 2, way > 0 ? ", more" : way < 0 ? ", less" : "", there ? ", highlighted already" : "");
  if (there && !way) return Press(kPadA, 0), true;
  if (part() == 2) Send(s, kAccept);  // only shown so far: now it is changed
  if (!changing() || !Walk(s, to, part, false, !way && mode < 0)) return true;
  if (mode >= 0) Walk(s, mode, now, true);
  else if (way) Send(s, way > 0 ? kRight : kLeft);
  return true;
}

// The game type of a race day (FE_RaceDayEventSettings_New.fng), and the car for it (Car_Select.fng; its arrows are the
// mouse's already).
bool TapOneRow(const Front& front, Point at) {
  if (front.pkgs.size() != 1) return false;
  const std::string name = PackageName(front.pkgs[0]);
  const uint32_t s = ScreenOf(front.pkgs[0]);
  if (s && name == "FE_RaceDayEventSettings_New.fng") {
    const bool more = RowAt(front, at, 0x39550BE5, 1, 8).n == 0, less = RowAt(front, at, 0x2200B752, 1, 8).n == 0;
    if (more || less) return Send(s, more ? kRight : kLeft), true;
    if (RowAt(front, at, 0xC0F0A1CA, 1).n == 0) return Press(kPadA, 0), true;
  }
  if (name == "Car_Select.fng" && RowAt(front, at, 0xF57A4BC6, 1, 6).n < 0 && RowAt(front, at, 0x068895F9, 1, 6).n < 0 &&
      RowAt(front, at, 0x321D416F, 1).n == 0)
    return Press(kPadA, 0), true;
  return false;
}

// Beside a question (FeDialog.fng with two buttons or more): B, as some can only be left with that and don't say so
// (how to pay for a part). Where B does nothing there, nor does this.
bool TapBesideDialog(const Front& front, Point at) {
  if (front.pkgs.size() != 1 || PackageName(front.pkgs[0]) != "FeDialog.fng" || !front.prompts.empty()) return false;
  int buttons = 0;
  Rect all{1e6f, 1e6f, -1e6f, -1e6f};
  for (const Target& t : front.targets) {
    if (!t.shown || !IsButton(t)) continue;
    buttons++;
    all = {std::min(all.x0, t.rect.x0), std::min(all.y0, t.rect.y0), std::max(all.x1, t.rect.x1), std::max(all.y1, t.rect.y1)};
  }
  if (buttons < 2 || (at.x > all.x0 - 40 && at.x < all.x1 + 40 && at.y < all.y1 + 70)) return false;
  PS_LOG("touch", "tap at %.0f, %.0f: beside the question, B", at.x, at.y);
  Press(kPadB, 0);
  return true;
}

bool TapRows(const Front& front, Point at) {
  return TapList(front, at) || TapBlueprint(front, at) || TapRaceDay(front, at) || TapEvents(front, at) || TapOneRow(front, at) ||
         TapBesideDialog(front, at);
}

// A finger that moves, each frame.
void DragFrame(uint32_t engine) {
  Drag d;
  {
    std::lock_guard<std::mutex> l(g_mu);
    d = g_drag;
    g_drag.began = g_drag.moved = false;
  }
  TransformFrame(engine, d);
  ListDragFrame(engine, d);
  if (d.began) {
    g_colours = {};
    if (Ld32(kColours)) g_colours = ColoursAt(LookAtFront(engine), d.start);
    if (g_colours.on != Colour::None) PS_LOG("touch", "drag from %.0f, %.0f: %s", d.start.x, d.start.y, g_colours.on == Colour::Hue ? "the hue bar" : "the colours");
  }
  if (g_colours.on == Colour::None) return;
  if (Ld32(kColours) != g_colours.screen) g_colours = {};  // (left meanwhile)
  else if (d.began || d.moved) SetColour(g_colours, d.at, d.began);
  if (!d.down) g_colours = {};
}

// A tap, on the game's thread before the menus' update.
void StartTap(uint32_t engine, Point at) {
  const Front front = LookAtFront(engine);
  if (front.pkgs.empty()) {  // a race, loading
    if (Logging()) PS_LOG("touch", "tap at %.0f, %.0f: no screen takes input", at.x, at.y);
    return;
  }
  if (Logging()) LogFront(front);
  g_ownPad = true;  // (only counts while no controller is connected)
  bool keyboard = false;
  for (uint32_t p : front.pkgs) {
    if (PackageName(p) == "Splash.fng") {
      Press(kPadStart, 0);
      PS_LOG("touch", "tap at %.0f, %.0f: Start", at.x, at.y);
      return;
    }
    keyboard |= PackageName(p) == "Keyboard.fng";
  }
  const Prompt* best = nullptr;
  for (const Prompt& p : front.prompts)
    if (p.rect.Distance(at) <= kReach && (!best || p.rect.Distance(at) < best->rect.Distance(at))) best = &p;
  // What the mouse can click, if nothing is right under the finger: the nearest.
  Point click = at;
  float nearest = kReach;
  bool under = false;
  const Target* on = nullptr;
  for (const Target& t : front.targets) {
    const float d = t.rect.Distance(at);
    if (d <= 0) under = true, on = &t;
    else if (d < nearest && !under) nearest = d, click = t.rect.Nearest(at), on = &t;
  }
  if (under) click = at;
  if (keyboard && !(best && best->rect.Has(at))) {  // (its keys aren't the mouse's: the app's own text field)
    PS_LOG("touch", "tap at %.0f, %.0f: the keyboard", at.x, at.y);
    std::lock_guard<std::mutex> l(g_mu);
    g_keyboard.asked++;
    return;
  }
  const Colours colour = under ? Colours() : ColoursAt(front, at);
  if (colour.on != Colour::None && best && colour.away < best->rect.Distance(at)) best = nullptr;  // (LT and RT are close to the hue bar)
  if (best && (best->rect.Has(at) || !under)) {
    PS_LOG("touch", "tap at %.0f, %.0f: button %04X %u", at.x, at.y, best->button, best->trigger);
    Press(best->button, best->trigger);
    return;
  }
  if (TapRewardCar(front, at) || TapRepair(front, at) || TapTransform(front, at) || TapRows(front, at)) return;
  if (colour.on != Colour::None) {
    PS_LOG("touch", "tap at %.0f, %.0f: a colour", at.x, at.y);
    return SetColour(colour, at, true);
  }
  if (OnlyGoesOn(front) || RewardTaken(front)) {
    PS_LOG("touch", "tap at %.0f, %.0f: A, all there is in%s", at.x, at.y, front.names.c_str());
    Press(kPadA, 0);
    return;
  }
  if (on && on->shown && TapReward(*on)) return;
  // A button that isn't the highlighted one: only highlighted, as the stick does. The next tap presses it.
  if (on && on->shown && Ld32(on->pkg + 0x8C) && Ld32(on->pkg + 0x8C) != on->obj && IsButton(*on)) {
    PS_LOG("touch", "tap at %.0f, %.0f: highlights %08X in%s", at.x, at.y, Ld32(on->obj + 0x10), front.names.c_str());
    Guest call;
    call(kSetButton, {on->pkg, on->obj, 1});
    call(kPlaySound, {Ld32(kSound), 5});
    return;
  }
  PS_LOG("touch", "tap at %.0f, %.0f: %s%s", at.x, at.y, under ? "on something in" : nearest < kReach ? "beside something in" : "on nothing in", front.names.c_str());
  g_at = click;
  g_step = Step::Over;
}

// ---- Skip Start Screen ----

std::atomic<bool> g_skipStart{false};

// START is pressed for the player as soon as the Start screen is there, and again until it is
// gone. Only the first time: the screen can be used after that. (The game's own wait before it
// takes START: sub_827B28C8 below.)
void SkipStartScreen(uint32_t engine) {
  static Clock::time_point pressed;
  static bool pressing = false;
  if (!g_skipStart.load(std::memory_order_relaxed)) {
    pressing = false;
    return;
  }
  bool there = false, takes = false;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4))
    if (PackageName(p) == "Splash.fng") there = true, takes = TakesInput(p);
  if (!there) {
    if (pressing) g_skipStart = pressing = false;
    return;
  }
  if (!takes || g_buttons.load() || (pressing && Clock::now() - pressed < std::chrono::milliseconds(300))) return;
  if (!pressing) PS_LOG("touch", "Start screen skipped");
  pressing = true;
  pressed = Clock::now();
  g_ownPad = true;  // (as a tap: without a controller connected the game has none to start with)
  Press(kPadStart, 0);
}

// ---- how far the start is ----

std::atomic<Startup> g_startup{Startup::Loading};

void NoteStartup(uint32_t engine) {
  const Startup was = g_startup.load(std::memory_order_relaxed);
  if (was == Startup::Beyond) return;
  static bool seen = false;  // (the Start screen)
  if (was == Startup::Loading) seen = false;
  bool splash = false, waits = false;
  std::string names;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4)) {
    const std::string name = PackageName(p);
    if (name == "Splash.fng") splash = true;
    if (TakesInput(p) && !IsMovie(p)) waits = true, names += " " + name;
  }
  if (waits && !splash) {  // "Loading <alias>" and the like close by themselves: there is nothing to press
    const Front f = LookAtFront(engine);
    waits = !f.targets.empty() || !f.prompts.empty();
  }
  if (!waits) return;
  const Startup now = seen && !splash ? Startup::Beyond : Startup::StartScreen;
  seen |= splash;
  if (now == was) return;
  g_startup = now;
  PS_LOG("touch", "start: %s (%s )", now == Startup::Beyond ? "past the Start screen" : "a screen waits for the player", names.c_str());
}

// ---- the game's keyboard ----

// Object 82B587B4: the text being typed; +0x27C its box: +4 what kind of text, +8 the
// text (u16), +0xC room, +0x10 longest, +0x1C cursor.
constexpr uint32_t kTextInput = 0x82B587B4;
constexpr uint32_t kTakes = 0x823F97A0;   // (box, character): whether that kind takes it
constexpr uint32_t kGetText = 0x823F8EF0;  // (): the text, ASCII
constexpr uint32_t kTextMoved = 0x823F9748, kTextShown = 0x823F9378;  // (box): after a change, as its keys do

uint32_t KeyboardBox(const std::vector<uint32_t>& front) {
  for (uint32_t p : front)
    if (PackageName(p) == "Keyboard.fng") {
      const uint32_t box = Ld32(kTextInput + 0x27C);
      return IsPointer(box) ? box : 0;
    }
  return 0;
}

void KeyboardFrame(uint32_t engine) {
  std::vector<uint32_t> front;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4))
    if (TakesInput(p)) front.push_back(p);
  const uint32_t box = KeyboardBox(front);
  std::unique_lock<std::mutex> l(g_mu);
  if (!box) {
    if (g_keyboard.open) PS_LOG("touch", "keyboard closed");
    g_keyboard.open = g_keyboardDone = g_keyboardCancel = false;
    return;
  }
  if (!g_keyboard.open) {  // just opened: what it has and takes
    l.unlock();
    GameKeyboard k;
    Guest call;
    const uint32_t text = call(kGetText, {});
    k.text = text ? reinterpret_cast<const char*>(Host(text)) : "";
    k.longest = std::min(Ld32(box + 0x10), std::max(Ld32(box + 0xC), 1u) - 1);
    k.capitals = Ld32(box + 4) == 5;
    for (int c = 32; c < 127; c++)
      if (call(kTakes, {box, uint64_t(c)}) & 0xFF) k.takes[c >> 6] |= 1ull << (c & 63);
    l.lock();
    k.opened = g_keyboard.opened + 1;
    k.asked = g_keyboard.asked;
    k.open = true;
    g_keyboard = k;
    PS_LOG("touch", "keyboard opened (kind %u, up to %u): '%s'", Ld32(box + 4), k.longest, k.text.c_str());
  }
  if (g_keyboardCancel) {
    g_keyboardCancel = g_keyboardDone = false;
    l.unlock();
    Press(kPadB, 0);
    return;
  }
  if (!g_keyboardDone || g_buttons.load()) return;
  g_keyboardDone = false;
  const std::string want = g_keyboardText;
  const GameKeyboard k = g_keyboard;
  l.unlock();
  // Written whole (its keys would play a sound for each letter), then shown, as after a key.
  const uint32_t text = Ld32(box + 8);
  uint32_t n = 0;
  for (char c : want) {
    if (k.capitals && c >= 'a' && c <= 'z') c = char(c - 32);
    if (!k.Takes(c) || n >= k.longest) continue;
    St16(text + 2 * n++, uint8_t(c));
  }
  St16(text + 2 * n, 0);
  St8(box, 0);
  St32(box + 0x1C, n);
  {
    Guest call;
    call(kTextMoved, {box});
    call(kTextShown, {box});
  }
  PS_LOG("touch", "keyboard: Done with '%s'", std::string(want).c_str());
  Press(kPadStart, 0);
}

// ---- menu pages ----

// Page: +0 its functions (+4: takes a controller's message), +0x1C how many
// rows, +0x20 the highlighted one, +0x24 its item. An option page also: +0x28
// what is open (1 a slider, 2 a list), +0x30 the list, +0x34 the slider.
constexpr uint32_t kOptionPageInput = 0x8240BA20;

constexpr uint32_t kSliderLess = 0xBD63B146, kSliderBar = 0x5FF17D71, kSliderMore = 0x41174459;  // (its pieces' names)

void MoveSlider(uint32_t page, uint32_t way) {
  Guest call;
  call(kOptionPageInput, {page, way, 0, 0, 0});
}

// The box of one of the things the mouse can be on (empty if it isn't there).
Rect RectOf(uint32_t engine, const std::function<bool(uint32_t obj)>& wanted, bool* found) {
  *found = false;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4)) {
    const uint32_t list = Ld32(p + 0xAC), n = TakesInput(p) && IsPointer(list) ? std::min(Ld32(p + 0xB0), 256u) : 0;
    for (uint32_t i = 0; i < n; i++) {
      const uint32_t obj = Ld32(list + i * 16);
      if (!IsPointer(obj) || (Ld32(obj + 0x1C) & 1) || !wanted(obj)) continue;
      *found = true;
      return MouseRect(list + i * 16);
    }
  }
  return {};
}

// Whether the finger is on a row of the open list (which lies over the options below it).
bool OnList(uint32_t engine) {
  for (uint32_t row = 1; row <= 5; row++) {
    bool found;
    const Rect r = RectOf(engine, [&](uint32_t o) { return Numbered(Ld32(o + 0x10), "LIST_BACKING_1_") == row; }, &found);
    if (found && r.Has(g_at)) return true;
  }
  return false;
}

// The finger on the slider's bar. Slider: +4 least, +8 most, +0xC step, +0x10
// value. It moves a step at a time, with what goes with it (the bar, the sound,
// the setting), so it is put one step away from where the finger is first.
void SetSlider(uint32_t page, uint32_t bar) {
  bool found;
  const Rect r = RectOf(Ld32(Ld32(kFEng)), [&](uint32_t o) { return o == bar; }, &found);
  if (!found) return;
  const float part = std::clamp((g_at.x - r.x0) / std::max(r.x1 - r.x0, 1.f), 0.f, 1.f);
  const uint32_t s = Ld32(page + 0x34);
  const float least = LdF(s + 4), most = LdF(s + 8), step = LdF(s + 0xC), now = LdF(s + 0x10);
  if (!(step > 0) || !(most > least)) return;
  const float to = std::clamp(least + std::round(part * (most - least) / step) * step, least, most);
  if (std::fabs(to - now) < step / 2) return;
  if (Logging()) PS_LOG("touch", "  slider %.3f to %.3f (%.3f to %.3f by %.3f)", now, to, least, most, step);
  StF(s + 0x10, to > now ? to - step : to + step);
  MoveSlider(page, to > now ? kRight : kLeft);
}
}  // namespace

namespace rt {
void TouchTap(double x, double y, double w, double h) {
  if (!(w > 0) || !(h > 0)) return;
  NoteTap();
  const double unit = std::max(kWidth / w, kHeight / h);  // (the picture's fit: bars beside or above it)
  std::lock_guard<std::mutex> l(g_mu);
  if (g_taps.size() < 4) g_taps.push_back({{float((x - w / 2) * unit), float((y - h / 2) * unit)}, Clock::now()});
}

void TouchDrag(DragStep step, double x, double y, double w, double h) {
  if (!(w > 0) || !(h > 0)) return;
  const double unit = std::max(kWidth / w, kHeight / h);
  const Point at{float((x - w / 2) * unit), float((y - h / 2) * unit)};
  std::lock_guard<std::mutex> l(g_mu);
  if (step == DragStep::Begin) g_drag = {true, true, false, at, at};
  else if (g_drag.down) g_drag.at = at, g_drag.moved = true;
  if (step == DragStep::End) g_drag.down = false;
}

void TouchTurn(double dx, double dy, double w, double h) {
  if (!(w > 0) || !(h > 0)) return;
  const double unit = std::max(kWidth / w, kHeight / h);
  std::lock_guard<std::mutex> l(g_mu);
  g_turn.dx += float(dx * unit), g_turn.dy += float(dy * unit);
}
void TouchFingers(int fingers, double x, double y, double movedX, double movedY, double w, double h) {
  static struct { int fingers = 0; bool dragging = false; double x = 0, y = 0, fromX = 0, fromY = 0; } f;  // (the app's main thread)
  const bool first = !f.fingers;
  if (fingers != f.fingers) {
    if (f.dragging) TouchDrag(DragStep::End, f.x, f.y, w, h);
    f = {fingers, false, x, y, x - (first ? movedX : 0), y - (first ? movedY : 0)};
  } else if (fingers == 2) {
    TouchTurn(x - f.x, y - f.y, w, h);
  }
  // A finger that stays after two drags once it has moved a bit: both are never lifted at quite the same time.
  if (fingers == 1 && !f.dragging && (first || std::hypot(x - f.fromX, y - f.fromY) >= 10)) {
    TouchDrag(DragStep::Begin, f.fromX, f.fromY, w, h);
    f.dragging = true;
  }
  if (f.dragging) TouchDrag(DragStep::Move, x, y, w, h);
  f.x = x, f.y = y;
}

PadState TouchPad(uint32_t user, const PadState& pad) {
  if (user != 0) return pad;
  PadState s = pad;
  if (s.connected) g_ownPad = false;
  else if (g_ownPad.load()) s.connected = true;
  else return s;
  if (const uint32_t b = g_buttons.load()) {
    s.buttons |= uint16_t(b);
    if ((b >> 16) == 1) s.leftTrigger = 255;
    if ((b >> 16) == 2) s.rightTrigger = 255;
    // Held long enough for a few of the game's readings.
    const auto held = Clock::duration(Clock::now().time_since_epoch().count() - g_pressedAt.load());
    if ((++g_pressReads >= 4 && held > std::chrono::milliseconds(100)) || held > std::chrono::seconds(3)) g_buttons = 0;
  }
  return s;
}

GameKeyboard KeyboardState() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_keyboard;
}

void KeyboardDone(const std::string& text) {
  std::lock_guard<std::mutex> l(g_mu);
  g_keyboardText = text;
  g_keyboardDone = g_keyboard.open;
}

void KeyboardCancel() {
  std::lock_guard<std::mutex> l(g_mu);
  g_keyboardCancel = g_keyboard.open;
}

bool PlayedByTouch() {
#ifndef __APPLE__
  // Desktop tests: PS_TOUCH_PLAY: as if by touch, with the host's scripted controller there.
  static const bool always = getenv("PS_TOUCH_PLAY") != nullptr;
  if (always) return true;
#endif
  return g_ownPad.load(std::memory_order_relaxed) || g_tapped.load(std::memory_order_relaxed);
}

void NoteTap() { g_tapped = true; }

void NoteController(uint32_t user, const PadState& pad) {
  if (user != 0) return;
  // (only what is newly pressed counts, not what is held through a tap; triggers from XInput's own 30 on)
  static std::atomic<uint32_t> before{0};
  static std::atomic<bool> there{false};
  const uint32_t held = !pad.connected ? 0
                                       : pad.buttons | (pad.leftTrigger > 30 ? 1u << 16 : 0) | (pad.rightTrigger > 30 ? 1u << 17 : 0);
  const uint32_t was = before.exchange(held);
  const bool connects = pad.connected && !there.exchange(pad.connected);
  if (!pad.connected) there = false;
  if (connects || held & ~was) g_tapped = false;
}

void SetSkipStartScreen(bool on) {
  g_skipStart = on;
  if (on) PS_LOG("touch", "skip start screen: on");
}

Startup StartupReached() { return g_startup.load(std::memory_order_relaxed); }

bool Driving() { return g_driving.load(std::memory_order_relaxed); }

void HoldRacePaused(bool on) { g_holdPaused = on; }

void TouchReset() {
  g_driving = g_holdPaused = false;
  std::lock_guard<std::mutex> l(g_mu);
  g_keyboard = {};
  g_keyboardDone = g_keyboardCancel = false;
  g_taps.clear();
  g_drag = {};
  g_transform = {};
  g_turn = {};
  g_colours = {};
  g_listDrag = {};
  g_mute = false;
  g_buttons = 0;
  g_ownPad = g_tapped = false;
  g_skipStart = false;
  g_startup = Startup::Loading;
  g_step = Step::None;
  g_inUpdate = false;
}
}  // namespace rt

#ifndef __APPLE__
// Desktop tests: PS_TOUCH="<seconds>:<x>:<y>,..." taps there (in the engine's units).
static void ScriptedTaps() {
  struct Scripted {
    double t;
    float x, y;
  };
  static std::vector<Scripted> taps = [] {
    std::vector<Scripted> v;
    for (const char* s = getenv("PS_TOUCH"); s && *s;) {
      Scripted t{};
      if (sscanf(s, "%lf:%f:%f", &t.t, &t.x, &t.y) == 3) v.push_back(t);
      s = strchr(s, ',');
      if (s) s++;
    }
    return v;
  }();
  static const Clock::time_point t0 = Clock::now();
  const double now = std::chrono::duration<double>(Clock::now() - t0).count();
  while (!taps.empty() && now >= taps.front().t) {
    TouchTap(kWidth / 2 + taps.front().x, kHeight / 2 + taps.front().y, kWidth, kHeight);
    taps.erase(taps.begin());
  }
  // PS_KEYBOARD="<seconds>:<text>,..." types that in the game's keyboard and presses Done
  // (or "<seconds>:-" for Cancel), as the app's text field does.
  static std::vector<std::pair<double, std::string>> typed = [] {
    std::vector<std::pair<double, std::string>> v;
    for (const char* s = getenv("PS_KEYBOARD"); s && *s;) {
      const char* end = strchr(s, ',');
      const std::string item(s, end ? end : s + strlen(s));
      if (const size_t colon = item.find(':'); colon != item.npos)
        v.push_back({atof(item.c_str()), item.substr(colon + 1)});
      s = end ? end + 1 : nullptr;
    }
    return v;
  }();
  while (!typed.empty() && now >= typed.front().first) {
    if (typed.front().second == "-") KeyboardCancel();
    else KeyboardDone(typed.front().second);
    typed.erase(typed.begin());
  }
  // PS_HOLD_PAUSED="<from>:<to>": races are held paused between those seconds.
  static double from = 0, to = 0;
  static const bool holds = getenv("PS_HOLD_PAUSED") && sscanf(getenv("PS_HOLD_PAUSED"), "%lf:%lf", &from, &to) == 2;
  if (holds) HoldRacePaused(now >= from && now < to);
  // PS_TOUCH_LOG with PS_TOUCH_PLAY: the car's speed, every 2 s of driving.
  static double said = 0;
  if (const DriveGauges g = TouchGauges(); Logging() && g.controls && now - said >= 2) {
    said = now;
    PS_LOG("touch", "%.0f s: speed %.0f, gear %d, %.0f rpm", now, double(g.speed), g.gear, double(g.rpm));
  }
}
#endif

// The menu engine's update, once a frame: (engine, time).
PPC_FUNC_IMPL(__imp__sub_824D36B8);
PPC_FUNC(sub_824D36B8) {
  const uint32_t engine = ctx.r3.u32;
#ifndef __APPLE__
  ScriptedTaps();
  static const bool skip = getenv("PS_SKIP_START") != nullptr;
  static bool set = false;
  if (skip && !set) set = true, SetSkipStartScreen(true);
#endif
  if (Logging()) {
    static std::string last;
    std::string now;
    for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4))
      now += " " + PackageName(p) + (TakesInput(p) ? "*" : "") + (Ld32(p + 0x20) ? "+" : "");
    static Clock::time_point changed;
    static bool looked = true;
    if (now != last) PS_LOG("touch", "screens:%s", now.c_str()), changed = Clock::now(), looked = false;
    last = now;
    if (!looked && Clock::now() - changed > std::chrono::milliseconds(1500)) looked = true, LogFront(LookAtFront(engine));
  }
  SkipStartScreen(engine);
  NoteStartup(engine);
  KeyboardFrame(engine);
  NoteDriving(engine);
  PauseIfHeld();
  DragFrame(engine);
  if (g_step == Step::None) {
    Point at;
    bool tap = false;
    {
      std::lock_guard<std::mutex> l(g_mu);
      while (!g_taps.empty() && Clock::now() - g_taps.front().when > kTapLasts) g_taps.pop_front();
      if (!g_taps.empty() && !g_buttons.load()) at = g_taps.front().at, g_taps.pop_front(), tap = true;
    }
    if (tap) StartTap(engine, at);
  }
  // The mouse is only there for the click: without one the engine runs as on the console.
  const bool click = g_step != Step::None;
  if (click) St8(engine + 1, 1);
  g_inUpdate = click;
  __imp__sub_824D36B8(ctx, base);
  g_inUpdate = false;
  if (!click) return;
  g_step = g_step == Step::Away ? Step::None : Step(int(g_step) + 1);
  if (g_step == Step::None) St8(engine + 1, 0);
}

// The game's start, each frame: (this); +4 what it is at (0x11 the Start screen), +0xC8 when that
// came up, in 1/4000 s. START is only taken 4 s later: to skip the screen, they are over at once.
constexpr uint32_t kGameTime = 0x83092270;
PPC_FUNC_IMPL(__imp__sub_827B28C8);
PPC_FUNC(sub_827B28C8) {
  const uint32_t self = ctx.r3.u32;
  if (g_skipStart.load(std::memory_order_relaxed) && Ld32(self + 4) == 0x11) {
    const uint32_t over = Ld32(kGameTime) - 4 * 4000 - 40;
    if (int32_t(Ld32(self + 0xC8) - over) > 0) St32(self + 0xC8, over);
  }
  __imp__sub_827B28C8(ctx, base);
}

// Where the mouse is (empty on the console): (this, { s16 x, y, wheel; u16 buttons }).
PPC_FUNC_IMPL(__imp__sub_823FE820);
PPC_FUNC(sub_823FE820) {
  if (!g_inUpdate) return __imp__sub_823FE820(ctx, base);
  const uint32_t info = ctx.r4.u32;
  const bool away = g_step == Step::Away;
  St16(info, uint16_t(int16_t(away ? -5000 : std::lround(g_at.x))));
  St16(info + 2, uint16_t(int16_t(away ? -5000 : std::lround(g_at.y))));
  St16(info + 4, 0);
  St16(info + 6, g_step == Step::Down ? 1 : 0);
}

// Whether the mouse can be on an object: the map's targets too, though hidden.
PPC_FUNC_IMPL(__imp__sub_823FE830);
PPC_FUNC(sub_823FE830) {
  const uint32_t obj = ctx.r4.u32;
  __imp__sub_823FE830(ctx, base);
  if (g_inUpdate && !ctx.r3.u32 && HubOf(obj)) ctx.r3.u64 = 1;
}

// A message is queued: (engine, message, from, package, to, controllers). The
// mouse's come from no controller, which the console's screens don't listen to.
PPC_FUNC_IMPL(__imp__sub_824D50C8);
PPC_FUNC(sub_824D50C8) {
  const uint32_t from = uint32_t(ctx.lr);
  if (g_inUpdate && from > 0x824D4778 && from < 0x824D4A74 && ctx.r8.u32 == 0) ctx.r8.u64 = 1;
  __imp__sub_824D50C8(ctx, base);
}

// The menus' sounds: (kSound's, which) and (its name).
PPC_FUNC_IMPL(__imp__sub_82449508);
PPC_FUNC(sub_82449508) {
  if (!g_mute) __imp__sub_82449508(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_82449578);
PPC_FUNC(sub_82449578) {
  if (!g_mute) __imp__sub_82449578(ctx, base);
}

// The career map's messages: (screen, message, object, ...). The first tap on a
// hub goes to it, as the stick does, the second opens it.
// (vinyl, what, steps): a step of the stick there, or a finger's. The game lets the skew go round below 0 but not above
// 127: by finger it does both.
PPC_FUNC_IMPL(__imp__sub_82777A50);
PPC_FUNC(sub_82777A50) {
  if (g_what >= 0) {
    const int skew = Ld8(ctx.r3.u32 + 0x2B) & 127;
    ctx.r4.s64 = g_what;
    ctx.r5.s64 = g_what == 3 ? ((skew + g_steps) & 127) - skew : g_steps;
  }
  __imp__sub_82777A50(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_8279DA30);
PPC_FUNC(sub_8279DA30) {
  uint32_t row = 0;
  if (ctx.r4.u32 == kReleased) {
    if (const uint32_t hub = HubOf(ctx.r5.u32, &row)) {
      const uint32_t map = Ld32(kMap);
      if (Ld32(map + 0x24) != hub) {
        Guest call;
        St32(call.scratch, row);
        call(0x827A0530, {map, call.scratch, hub});
        call(kPlaySound, {Ld32(kSound), 7});
      } else {
        ctx.r4.u64 = kAccept;
        ctx.r5.u64 = 0;
      }
    }
  }
  __imp__sub_8279DA30(ctx, base);
}

// A menu's messages: (screen, message, object, ...); +0x20 its open pages, the
// last one on top. The first tap on a row highlights it, as the stick does; one on the
// highlighted row accepts, as A does. The same in an option's open list.
PPC_FUNC_IMPL(__imp__sub_824088F0);
PPC_FUNC(sub_824088F0) {
  const uint32_t screen = ctx.r3.u32, obj = ctx.r5.u32;
  if (ctx.r4.u32 != kPressed || !IsPointer(obj)) return __imp__sub_824088F0(ctx, base);
  const uint32_t pages = screen + 0x20;
  const uint32_t page = Ld32(pages) != pages && Ld32(pages + 4) ? Ld32(pages + 4) - 4 : 0;
  if (!page) return __imp__sub_824088F0(ctx, base);
  const bool options = Ld32(Ld32(page) + 4) == kOptionPageInput;
  const uint32_t name = Ld32(obj + 0x10);
  const uint32_t open = options ? Ld32(page + 0x28) : 0;
  if (Logging()) PS_LOG("touch", "  %08X in a page of %u, at %u, options %d open %u", name, Ld32(page + 0x1C), Ld32(page + 0x20), options, open);
  const PPCContext message = ctx;
  auto send = [&](uint32_t what) {  // to the screen, as from the controller
    ctx = message;
    ctx.r4.u64 = what;
    ctx.r5.u64 = 0;
    __imp__sub_824088F0(ctx, base);
  };
  const uint32_t row = Numbered(name, options ? "OPTION_GROUP_" : "ITEM_GROUP_");
  if (open == 1) {
    if (name == kSliderLess || name == kSliderMore) return MoveSlider(page, name == kSliderLess ? kLeft : kRight);
    if (name == kSliderBar) return SetSlider(page, obj);
  }
  if (open == 2) {
    if (const uint32_t choice = Numbered(name, "LIST_BACKING_1_")) {
      const uint32_t list = Ld32(page + 0x30), was = Ld32(list + 0x18);  // (+0x18: the highlighted one)
      {
        Guest call;
        call(0x824225A0, {list, choice - 1, uint64_t(-1)});
      }
      if (Ld32(list + 0x18) != was) return;
      return send(kAccept);
    }
    if (OnList(Ld32(Ld32(kFEng)))) return;
  }
  if (row && row <= Ld32(page + 0x1C)) {
    if (open) {  // the value being changed is taken; on its own row that's all
      send(kAccept);
      if (row == Ld32(page + 0x20) + 1) return;
    }
    if (Ld32(page + 0x20) != row - 1) {
      Guest call;
      call(0x82409D08, {page, row - 1, 0});  // (with its sound)
      return;
    }
    return send(kAccept);
  }
  __imp__sub_824088F0(ctx, base);
}
