// Aspect Ratio "fill": the game's hooks (recomp/prostreet*.toml midasm_hook).
#include "aspect.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "rt.h"

using namespace rt;

namespace {
std::atomic<double> g_squeeze{1};  // 16:9 / screen: < 1 when filling a wider screen
// Whether this frame set up a 3D view, and whether it was decided (at the
// last swap) to draw this frame squeezed: the front end and the presenter
// follow that, the 3D views always are (a frame changing between the two
// shows one frame squeezed or stretched).
std::atomic<bool> g_has3D{false}, g_fillFrame{false};
std::atomic<double> g_feScale{0.69};  // the front end's 2D x scale, unsqueezed (sub_82284880; 0.69 seen)
// Screens shown 16:9 with black side bars, as ThirteenAG's NFS ProStreet
// Fusion Fix does on PC (GPL-3.0; it bars loading screens and the match-up
// too: here they keep Fill, which looked right in b10). The career map's
// picture ends at the 16:9 edges and its event icons are separate pieces:
// stretched to the screen's edge, the map slid under them (b10). While it is
// loaded the game draws as on the console (no wider camera, no squeezed
// menus) and the frame is presented 16:9 between bars, like movies.
// (the names: the game's own strings; the check: its package lookup)
constexpr uint32_t kBarScreens[] = {
    0x82096C40,  // FEHubMap.fng (career map)
};
// Movies too (EA logo, Attract, cutscenes; not the Start screen's background,
// FE_BG, which fills the screen like the menus over it): the
// picture is a screen-wide quad that isn't squeezed, but the game goes on
// setting up its 3D views behind it, so "no 3D view this frame" misses them.
// The test is the game's own for drawing nothing but the movie (sub_82265F20).
constexpr uint32_t kMoviePlayer = 0x82C32C40;      // the movie player (0: none), +8 its state
constexpr uint32_t kMoviePlaying = 5;
constexpr uint32_t kFEng = 0x82C32A9C;             // the front end (cFEng*)
constexpr uint32_t kFindPackage = 0x823FF678;      // (cFEng*, name) -> the loaded package or 0
constexpr uint32_t kSpriteMatrixCache = 0x82C3207C;  // sub_8226B778: the matrix it last worked from (see PsFrontEndScale)
std::atomic<bool> g_bars{false};
std::atomic<bool> g_startScreenMovie{false};  // the last movie opened is FE_BG
std::atomic<uint32_t> g_barsChecked{0};  // the frame they were last looked up in
std::atomic<uint32_t> g_frame{0}, g_logViews{0}, g_hidden{0}, g_extended{0};
bool g_frontEndClip = true;  // PS_ASPECT_NO_CLIP: keep front-end pieces past the 16:9 edges (to compare)
// PS_ASPECT_LOG=n: what one frame in every n sets up
bool Logging() { return g_logViews && g_frame.load() % g_logViews == 0; }
}  // namespace

namespace rt {
void SetAspectFill(double screenAspect) {
  double s = screenAspect > 16.0 / 9 + 0.01 ? (16.0 / 9) / screenAspect : 1;
  g_squeeze = s;
  g_has3D = g_fillFrame = false;
  g_frame = 0;
  g_logViews = getenv("PS_ASPECT_LOG") ? uint32_t(atoi(getenv("PS_ASPECT_LOG"))) : 0;
  g_frontEndClip = getenv("PS_ASPECT_NO_CLIP") == nullptr;
  PS_LOG("aspect", s < 1 ? "fill: screen %.3f:1, the game's 3D views %.1f%% wider" : "16:9 (screen %.3f:1)", screenAspect,
         (1 / s - 1) * 100);
}

void AspectMovieOpened(const std::string& name) {
  g_startScreenMovie = name.size() >= 5 && (name[0] | 32) == 'f' && (name[1] | 32) == 'e' && name[2] == '_' &&
                       (name[3] | 32) == 'b' && (name[4] | 32) == 'g';
}

bool AspectFrameDone() {
  bool fill = g_fillFrame.load();
  // (bars: the front end not looked at for a second, e.g. a movie: none)
  if (g_frame.load() - g_barsChecked.load() > 60) g_bars = false;
  g_fillFrame = g_squeeze.load() < 1 && g_has3D.exchange(false) && !g_bars.load();
  uint32_t n = ++g_frame;
  uint32_t hidden = g_hidden.exchange(0), extended = g_extended.exchange(0);
  if (Logging())
    PS_LOG("aspect", "frame %u: %s; front end past the 16:9 edges: %u pieces hidden, %u sides extended", n,
           fill ? "fill" : "16:9", hidden, extended);
  return fill;
}
}  // namespace rt

// After the projection's horizontal scale is worked out (sub_821DEB00):
// f5 = cot(fov/2), r7 the view (+8: its id). The matrix, the
// view-projection and the culling planes all come from it.
void PsProjectionScale(PPCRegister& f5, PPCRegister& r7) {
  uint32_t id = Ld32(r7.u32 + 8);
  if (Logging()) PS_LOG("aspect", "  view %u: x scale %.4f", id, f5.f64);
  double s = g_squeeze.load();
  // Only the camera's views: the player's (1, 5; 2, 6 the second screen's)
  // and the front end's 3D car (40). Cube maps (41-46: 90 degrees a face),
  // shadow and light views (19-34) keep their shape.
  if (s >= 1 || !(id == 1 || id == 2 || id == 5 || id == 6 || id == 40)) return;
  if (g_bars.load()) return;  // a 16:9 screen: as the console draws it
  f5.f64 = double(float(f5.f64 * s));
  g_has3D = true;
}

// The front end's 2D projection (sub_82284880): f13 its x scale.
void PsFrontEndScale(PPCRegister& f13) {
  if (Logging()) PS_LOG("aspect", "  front end: x scale %.6f", f13.f64);
  if (f13.f64 > 0) g_feScale = f13.f64;
  // Once a frame (the game's main thread, between its own calls): whether a
  // screen for bars is loaded. The game's lookup runs on this thread's
  // context, saved and put back around it (this hook is mid-function).
  if (g_squeeze.load() < 1 && g_barsChecked.load() != g_frame.load()) {
    g_barsChecked = g_frame.load();
    uint32_t player = Ld32(kMoviePlayer);
    const bool movie = player && Ld32(player + 8) == kMoviePlaying && !g_startScreenMovie.load();
    uint32_t bars = 0;  // the screen's name
    if (uint32_t feng = Ld32(kFEng)) {
      PPCContext& ctx = CurrentContext();
      PPCContext saved = ctx;
      ctx.r1.u64 = (saved.r1.u32 - 0x400) & ~0xFull;  // (below what this function keeps under its stack pointer)
      for (uint32_t name : kBarScreens)
        if (uint32_t(CallGuest(kFindPackage, {feng, name}))) {
          bars = name;
          break;
        }
      // PS_FE_LIST: log the loaded screens (every .fng name in the game's data, asked) once a second
      static const bool list = getenv("PS_FE_LIST") != nullptr;
      if (list && g_frame.load() % 60 == 0) {
        static std::vector<uint32_t> names;
        if (names.empty())
          for (uint32_t a = 0x82000000; a < 0x82100000; a++)
            if (Ld32(a) == 0x2E666E67 && *reinterpret_cast<uint8_t*>(Host(a + 4)) == 0) {  // ".fng\0"
              uint32_t b = a;
              while (*reinterpret_cast<uint8_t*>(Host(b - 1)) >= 0x20 && *reinterpret_cast<uint8_t*>(Host(b - 1)) < 0x7F) b--;
              names.push_back(b);
            }
        std::string on;
        for (uint32_t n : names)
          if (uint32_t(CallGuest(kFindPackage, {feng, n}))) {
            on += " ";
            on += reinterpret_cast<const char*>(Host(n));
          }
        PS_LOG("aspect", "loaded:%s", on.c_str());
      }
      ctx = saved;
    }
    static uint32_t last = 0;
    const uint32_t now = movie ? kMoviePlayer : bars;
    if (now != last)
      PS_LOG("aspect", "%s%s", now ? "16:9 with bars: " : "fill again",
             movie ? "movie" : bars ? reinterpret_cast<const char*>(Host(bars)) : "");
    last = now;
    g_bars = now != 0;
  }
  if (g_fillFrame.load()) f13.f64 = double(float(f13.f64 * g_squeeze.load()));
  // The matrix goes to the same place each frame (83076160), and the front
  // end's sprites hand that pointer to sub_8226B778, which keeps what it
  // worked out from the last call (82C32078: +0x10 the effect, +4 the matrix,
  // +0 its third argument) and uses it again while those are the same:
  // on the console the matrix never changes. On a screen where nothing else
  // sets a matrix (the Start screen), the one from a 16:9 frame (a movie) then
  // stayed: the menus were drawn unsqueezed and stretched with the frame, or
  // not, depending on what came before. So when the scale changes, it forgets.
  static double applied = 0;
  if (f13.f64 != applied) {
    applied = f13.f64;
    St32(kSpriteMatrixCache, 0);
  }
}

// A front-end quad (sub_822664D0, after it wrote the four corners: r3 the
// vertices, 0x20 bytes each: x, y, z, colour (4 bytes), u, v, u2, v2; x is
// before the front end's 2D x scale (the shader's: 0.69, squeezed when
// filling): the console's 16:9 screen is |x| <= 1 / 0.69). Filling, the
// screen shows past those edges, to 1 / (0.69 x squeeze), where the front
// end was never meant to be seen:
// - a quad entirely past an edge is one the console never shows (pieces it
//   slides in or has finished with; b9: half a menu at the left of the race
//   match-up): moved off the screen
// - a wide quad that reaches an edge (to within 4 pixels) and stops short
//   of the screen's (backgrounds and panels laid out to the console's edge
//   or a little past it; b9: the career map, a dark panel ending at the
//   right of a pop-up): its outer side is moved to the screen's edge, the
//   texture stretched with it. Only when the quad is wide (the move 12% of
//   its width or less): smaller pieces at the edge keep their shape. (The
//   career map, whose icons are separate pieces, is shown with bars instead.)
void PsFrontEndQuad(PPCRegister& r3) {
  if (!g_fillFrame.load() || !g_frontEndClip) return;
  float q[4][8];
  for (int i = 0; i < 4; i++)
    for (int k = 0; k < 8; k++) {
      uint32_t v = Ld32(r3.u32 + i * 0x20 + k * 4);
      memcpy(&q[i][k], &v, 4);
    }
  float lo = std::min({q[0][0], q[1][0], q[2][0], q[3][0]}), hi = std::max({q[0][0], q[1][0], q[2][0], q[3][0]});
  double edge = 1 / g_feScale.load(), screen = edge / g_squeeze.load();
  double px = 2.0 / 1280 * edge, near = 4 * px;  // a console pixel; "at the edge" (the career map's is 1.6 in)
  auto put = [&](int i, int k, float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    St32(r3.u32 + i * 0x20 + k * 4, u);
  };
  if (hi <= -edge + px || lo >= edge - px) {  // entirely past an edge
    for (int i = 0; i < 4; i++) put(i, 0, float((lo < 0 ? -20 : 20) * edge));
    g_hidden++;
    return;
  }
  // Axis-aligned: two corners on each side, each with a partner across at its y.
  int partner[4] = {-1, -1, -1, -1};
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 4; j++)
      if (j != i && std::fabs(q[i][1] - q[j][1]) < 1e-4f && std::fabs(q[i][0] - q[j][0]) > 1e-4f) partner[i] = j;
  for (int i = 0; i < 4; i++)
    if (partner[i] < 0 || (std::fabs(q[i][0] - lo) >= 1e-4f && std::fabs(q[i][0] - hi) >= 1e-4f)) return;
  // Moves the corners on one side to x = to (the texture stretched with them).
  auto move = [&](float from, float to) {
    for (int i = 0; i < 4; i++)
      if (std::fabs(q[i][0] - from) < 1e-4f) put(i, 0, to);
  };
  double w = hi - lo;
  if (lo <= -edge + near && lo > -screen && (lo + screen) <= 0.12 * w) {
    move(lo, float(-screen - px));
    g_extended++;
  }
  if (hi >= edge - near && hi < screen && (screen - hi) <= 0.12 * w) {
    move(hi, float(screen + px));
    g_extended++;
  }
}

// A screen-space quad (sub_82276CB0, at entry): the
// rear-view mirror and picture-in-picture, placed in fractions of the screen
// (f1 x, f2 y, f3 width, f4 height; a negative width mirrors it), past the
// front end's matrix: squeezed about the centre like the front end.
void PsScreenQuad(PPCRegister& f1, PPCRegister& f2, PPCRegister& f3, PPCRegister& f4) {
  if (Logging()) PS_LOG("aspect", "  screen quad: x %.3f y %.3f w %.3f h %.3f", f1.f64, f2.f64, f3.f64, f4.f64);
  if (!g_fillFrame.load()) return;
  double s = g_squeeze.load();
  f1.f64 = double(float(0.5 + (f1.f64 - 0.5) * s));
  f3.f64 = double(float(f3.f64 * s));
}
