// Fixes for bugs in the game itself (recomp/prostreet.toml midasm_hook).
//
// Brake lights: while the car moves forward (speed 1 and up), the game lit
// them only once the brake was past 80%, so with a trigger they mostly came on
// when ABS pulsed the brake fully, late. When stopped or reversing it already
// lit them with any brake (past 0.000001). The same fix as FusionFix's for the
// PC version (ThirteenAG/WidescreenFixesPack, NFSProStreet.FusionFix, GPL-3.0):
// the forward check compares with 0 instead, so any brake lights them.
//
// 8262EA70  lfs   f0, 0.8          (shared constant: the check is changed here, not the value)
// 8262EA74  fcmpu cr6, f1, f0      f1: the car's brake, 0-1
// 8262EA78  bgt   lights on
#include <cstdlib>

#include "rt.h"

void PsBrakeLightThreshold(PPCRegister& f0) {
  static const bool off = getenv("PS_NO_BRAKE_LIGHT_FIX") != nullptr;  // (desktop: the game's own behaviour)
  if (!off) f0.f64 = 0.0;
}
