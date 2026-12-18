#pragma once

#include <cstdint>

namespace rt {
// Shadow Quality (Display tab): percent of the game's own 1600x1600 shadow
// map, drawn at the render scale like everything else. 200 (Ultra), 150
// (High), 100 (the game's), 75, 50, or 0: no shadows. Anything else means 100.
// Set before boot, before the game creates its shadow surfaces.
void SetShadowQuality(uint32_t percent);
// While the game runs (the in-game menu): Off at once, the map's size at the
// next frame (live_surfaces.h).
void ChangeShadowQuality(uint32_t percent);
// The last one asked for couldn't be made for want of guest memory: it is used
// from the next boot (the game then sizes its own around it).
bool ShadowQualityWaiting();
// The desktop host's way in (PS_SHADOW_RESOLUTION): the same percents.
void SetShadowResolution(uint32_t percent, double renderScale);
}
