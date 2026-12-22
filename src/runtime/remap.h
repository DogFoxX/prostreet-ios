#pragma once
// Remapped driving controls (0.1.3, Controls tab, "Remap Controls"). Each driving action of the
// game's controller Configuration 1 is given a control of the player's choice. While a race is
// driven (rt::Driving: a race's HUD is up and no screen takes input), controller 0's state is
// rewritten so that the game sees each action on its Configuration 1 control. Menus, the pause
// menu and loading screens get the controller as it is. The left stick (steering) and Start are
// never remapped.
#include <cstddef>
#include <cstdint>

#include "input.h"

namespace rt {

// What can be bound. kNone: the action has no control.
enum class DriveControl : uint8_t {
  kNone = 0,
  kA, kB, kX, kY, kLB, kRB, kLT, kRT, kView, kL3, kR3,
  kDpadUp, kDpadDown, kDpadLeft, kDpadRight,
  kRsUp, kRsDown, kRsLeft, kRsRight,
  kCount,
};

// The settings' name of each control (index: DriveControl), and how it is shown.
struct DriveControlInfo {
  const char* id;
  const char* title;
};
inline constexpr DriveControlInfo kDriveControls[] = {
    {"", "None"},
    {"a", "A"},
    {"b", "B"},
    {"x", "X"},
    {"y", "Y"},
    {"lb", "LB"},
    {"rb", "RB"},
    {"lt", "LT"},
    {"rt", "RT"},
    {"view", "View"},
    {"l3", "Left Stick Press"},
    {"r3", "Right Stick Press"},
    {"dpad-up", "D-Pad Up"},
    {"dpad-down", "D-Pad Down"},
    {"dpad-left", "D-Pad Left"},
    {"dpad-right", "D-Pad Right"},
    {"rs-up", "Right Stick Up"},
    {"rs-down", "Right Stick Down"},
    {"rs-left", "Right Stick Left"},
    {"rs-right", "Right Stick Right"},
};
static_assert(sizeof kDriveControls / sizeof kDriveControls[0] == size_t(DriveControl::kCount));

// The driving actions, in the order the launcher lists them, with their control in the game's
// Configuration 1 (which is also the default bind).
struct DriveActionInfo {
  const char* id;
  const char* title;
  DriveControl config1;
};
inline constexpr DriveActionInfo kDriveActions[] = {
    {"accelerate", "Accelerate", DriveControl::kRT},
    {"brake", "Brake/Reverse", DriveControl::kLT},
    {"handbrake", "Handbrake", DriveControl::kA},
    {"nitrous", "Nitrous", DriveControl::kB},
    {"lookBack", "Look Back", DriveControl::kY},
    {"changeView", "Change View", DriveControl::kX},
    {"shiftUp", "Shift Up", DriveControl::kRsUp},
    {"shiftDown", "Shift Down", DriveControl::kRsDown},
    {"clutch", "Clutch", DriveControl::kLB},
    {"arrows", "Arrow Indicators", DriveControl::kDpadUp},
    {"bestLine", "Best Line Indicators", DriveControl::kDpadDown},
    {"leaderboard", "Leaderboard", DriveControl::kDpadLeft},
    {"minimap", "Minimap", DriveControl::kDpadRight},
    {"resetCar", "Reset Car", DriveControl::kView},
};
inline constexpr int kDriveActionCount = int(sizeof kDriveActions / sizeof kDriveActions[0]);

// The binds, one for each of kDriveActions (kNone: unbound). Before boot, or any thread.
void SetDriveBinds(const DriveControl (&binds)[kDriveActionCount]);

// Controller 0's state as the game should see it: rewritten while driving, else `pad` as it is.
// Game threads (xam.cpp's Pad).
PadState DriveRemap(uint32_t user, const PadState& pad);

}  // namespace rt
