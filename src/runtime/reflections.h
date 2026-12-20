#pragma once

#include <cstdint>

namespace rt {
// Set before boot. scalePercent multiplies both dimensions of the game's own
// reflection targets (cube faces 256x256, rear-view mirror 320x240):
// 300 (Ultra), 200 (High), 100 (Medium: the game's own), 75 (Low), 50 (Very Low);
// anything else means 100. The global Render Scale is applied by the renderer
// on top of these guest sizes, as for every other target.
void SetReflectionSettings(uint32_t scalePercent, uint32_t updatesPerSecond);
// updatesPerSecond: 15, 20, 25, 30, 40, 48 or 60 (Performance tab, 0.1.3), or 0: every frame
// the game draws (Follow FPS Limit); anything else means 30.
// While the game runs (the in-game menu): the update rate at once, the size at
// the next frame (live_surfaces.h), with the same percents.
void SetReflectionRate(uint32_t updatesPerSecond);
void ChangeReflectionQuality(uint32_t scalePercent);
// The last size asked for couldn't be made for want of guest memory (as ShadowQualityWaiting).
bool ReflectionQualityWaiting();
}
