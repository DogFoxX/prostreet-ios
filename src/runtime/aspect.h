#pragma once
// Aspect Ratio "fill" (Display tab): on a screen wider than 16:9 the race and
// the garage get a wider view (Hor+) that fills the screen, the menus and HUD
// keep their 16:9 shape in the middle, and movies stay 16:9.
//
// The game still draws 1280x720. Its 3D views get a projection squeezed
// horizontally by 16:9 / screen (more of the world in the same pixels), its
// 2D front end the same squeeze about the centre, and the presenter stretches
// the frame back out to the screen's width. A frame with no 3D view (loading
// screens), a movie (not the Start screen's background) or the career map isn't squeezed and shows 16:9. The Metal renderer draws
// those 1280 guest pixels across with screen / 16:9 times more host pixels
// (gpu::MetalOptions::widthFactor), so the stretch adds no blur: 100% on a
// 19.5:9 screen is 1565x720.
#include <cstdint>
#include <string>

namespace rt {

// The screen's width / height; 0 (or 16:9 or narrower) turns it off. Before boot.
void SetAspectFill(double screenAspect);
// VdSwap: whether the frame being handed over was drawn squeezed (and so is
// to be stretched to the screen). Starts the next frame.
bool AspectFrameDone();

// A movie file was opened (its name without the folders): the one that plays next.
void AspectMovieOpened(const std::string& name);

constexpr uint32_t kSwapFillMagic = 0x46494C4C;  // 'FILL' in the swap packet (gpu.cpp)

}  // namespace rt
