#pragma once
// What the built-in mods (mods.h) say about a car in the Car Lot, for the cheats' hooks
// on the same routines (cheats.cpp).
#include "rt.h"

namespace rt {

// Does a car (its record) cost its price even if an installed pack has it? With Multi
// Unlocker, by its options, and with Economy Overhaul.
bool PackCarCostsCash(PPCContext& ctx, uint8_t* base, uint32_t car);
// Does the Car Lot's car need a tier the career hasn't reached (r3: 0 if so)? The game's
// own answer, but for the Booster Pack cars Multi Unlocker's option.
void CarTierReached(PPCContext& ctx, uint8_t* base, PPCFunc* game);

}  // namespace rt
