#pragma once
#import <UIKit/UIKit.h>

// "Remap Controls" (Controls tab, Controller): each driving action of the game's controller
// Configuration 1 and its control, which a tap or A changes (docs/DESIGN.md, "Remap Controls").
// The binds are PSSettings.driveBinds; the game gets them at Play (src/runtime/remap.h).
UIViewController* PSRemapSheet(void);
