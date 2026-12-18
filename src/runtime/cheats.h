#pragma once
// The built-in cheats (docs/DESIGN.md, Cheats tab). All off by default; they
// change what the game's own routines do, and only for the player's car. The
// disc, the packs and the databases are never changed.
#include <atomic>
#include <cstdint>

namespace rt {

// On or off; the in-game menu changes it while the game's threads read it.
class CheatSwitch {
 public:
  CheatSwitch(bool on = false) : on_(on) {}
  CheatSwitch(const CheatSwitch& o) : on_(bool(o)) {}
  CheatSwitch& operator=(const CheatSwitch& o) { return *this = bool(o); }
  CheatSwitch& operator=(bool on) {
    on_.store(on, std::memory_order_relaxed);
    return *this;
  }
  operator bool() const { return on_.load(std::memory_order_relaxed); }

 private:
  std::atomic<bool> on_;
};

struct CheatChoice {
  CheatSwitch infiniteCash;     // the career's cash is kFullCash and stays there; kept when turned off
  CheatSwitch infiniteNitrous;  // a shot used is given back
  CheatSwitch nitrousRefill;    // no wait before the next shot
  CheatSwitch noDamage;
  CheatSwitch neverBlowEngine;
  CheatSwitch infiniteMarkers;  // repair and totaled markers
  CheatSwitch maxGrip;          // the drag burnout's grip
  CheatSwitch unlockCars;       // the Car Lot: no tier locks, premium and collector's cars for cash
  CheatSwitch unlockEverything; // the game's own "unlockallthings"
  CheatSwitch codeRewards;      // what its secret codes give, once for each career
};
constexpr int32_t kFullCash = 99999999;  // also the most the launcher's Set Cash takes

// Before Boot.
void SetCheats(const CheatChoice& choice);
// While the game runs, from any thread: the switches.
void ChangeCheats(const CheatChoice& choice);
// Each of the game's frames, on its thread: what a changed switch needs done.
void CheatsFrame();
// By Boot, with the game in memory and not started yet.
void CheatsStart();

}  // namespace rt
