#pragma once
// The built-in mods (docs/DESIGN.md, Game tab): changes to the game's attribute
// databases, applied in memory as the game loads them. The disc, the packs and
// the save are never changed.
#include <cstdint>

namespace rt {

enum class Handling : uint8_t { Game, NoobsOverhaul, SharpDriving };
enum class Economy : uint8_t { Game, Ryo, Grinder, Sponsor, Sheik };

enum class Level : uint8_t { Normal, Hard, Extreme };
enum class RepairMarkers : uint8_t { Game, More, Fewer };

// The options count only while their mod is on.
struct ModChoice {
  Handling handling = Handling::Game;
  struct {
    bool fastSteering = false;  // in Speed Challenges
    Level ai = Level::Normal, drift = Level::Normal;
    bool gameGrip = false;  // 1.0, the game's own (the mod: 1.1)
    bool hardcoreDamage = false;
    bool noTopSpeed = false;  // (the mod: about 400 km/h)
    bool fastShift = false, driftAllCars = false, driftEqual = false, nitrous = false, mcLarenSound = false;
  } noob;
  bool sharpNoAssists = false;
  Economy economy = Economy::Game;
  bool repairCosts = false;
  RepairMarkers repairMarkers = RepairMarkers::Game;
  bool multiUnlocker = false;
  struct {  // Multi Unlocker's scripts, all on as the mod's default
    bool boosterCars = true;
    bool boosterFree = false;       // the Booster Pack cars cost nothing
    bool boosterFromStart = false;  // and need no tier
    bool collectorCars = true, collectorDays = true;
  } unlocker;
  bool steeringFix = false;
  bool hoodCam = false;
  bool hardcoreKings = false;
  bool kingsReduced = false;
};
// Before Boot; the game reads its databases while it starts.
void SetMods(const ModChoice& choice);

}  // namespace rt

// The tables tools/gen_mods.py makes (mods_data.cpp).
namespace mods {

struct Table {
  const uint32_t* words;
  uint32_t count;
};
struct FieldDef {
  uint32_t field, type;
  uint16_t offset, size, max, flags;
};
struct ClassDef {
  uint32_t key, first, count;
};
enum FieldFlags : uint16_t { kArray = 1, kInLayout = 2 };
enum Op : uint32_t { kNode = 1, kSet, kCopy, kRename, kDelete, kResize, kAdd, kSetPart };

extern const FieldDef kFieldDefs[];
extern const ClassDef kClassDefs[];
extern const uint32_t kClassDefCount;
extern const Table kNoobHandling, kSharpDriving, kSteeringFix, kHoodCam, kEconomyRyo, kEconomyGrinder, kEconomySponsor,
    kEconomySheik, kHardcoreKings, kBoosterCars, kBoosterTiers, kCollectorCars, kCollectorDays;
extern const Table kNoobSteeringFast, kNoobAiHard, kNoobAiExtreme, kNoobDriftHard, kNoobDriftExtreme, kNoobGripGame,
    kNoobDamageHardcore, kNoobNoTopSpeed, kNoobFastShift, kNoobDriftAllCars, kNoobDriftEqual, kNoobNitrous,
    kNoobMcLarenSound, kSharpNoAssists, kKingsReduced, kEconomyRepairCosts, kEconomyMoreMarkers, kEconomyFewerMarkers;

}  // namespace mods
