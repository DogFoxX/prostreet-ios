// The game's speed: ProStreet turns each frame's real duration into whole
// 1/3600 s ticks of game time (carrying the remainder), so at any frame rate
// it should advance 3600 ticks a real second (desktop: 120 a frame at 30 fps,
// 90 at 40). The perf log reports it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <functional>

#include "cheats.h"
#include "hd_textures.h"
#include "game_speed.h"
#include "rt.h"

namespace {
std::atomic<uint64_t> g_ticks{0}, g_frames{0};
}

namespace rt {
void GameTicks(uint64_t* ticks, uint64_t* frames) {
  *ticks = g_ticks.load();
  *frames = g_frames.load();
}

void LatMark(char what) {
  using clock = std::chrono::steady_clock;
  static const double from = getenv("PS_LAT_LOG") ? atof(getenv("PS_LAT_LOG")) : -1;
  if (from < 0) return;
  static const clock::time_point t0 = clock::now();
  double t = std::chrono::duration<double>(clock::now() - t0).count();
  if (t < from || t > from + 3) return;
  PS_LOG("lat", "%c %.2f ms thread %zx", what, t * 1000, std::hash<std::thread::id>()(std::this_thread::get_id()) & 0xFFFF);
}
}  // namespace rt

// sub_825E93A0 at 0x825E951C: r30 = ticks.
void PsGameTicks(PPCRegister& r30) {
  g_ticks += uint32_t(std::max(0, int32_t(r30.u32)));
  g_frames++;
  rt::LatMark('T');
  rt::CheatsFrame();
  rt::ButtonPromptsFrame();
}
