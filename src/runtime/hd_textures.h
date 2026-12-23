#pragma once
// The HD UI and HD Liveries mods (docs/DESIGN.md, Game tab): when the game makes
// one of its textures, its header is pointed at an HD picture from the mod's pack
// (assets/mods/*.pak, made by tools/gen_textures.py). The renderer draws it like
// any other texture; what the game itself knows about the texture stays the same.
#include <string>

namespace rt {

// Before Boot: the packs' files, empty for a mod that is off.
void SetHdTextures(const std::string& uiPack, const std::string& liveriesPack);

// The game's button prompts, by the controller in use: the pack with the PlayStation's
// (tools/gen_buttons.py; before Boot), and which ones to show (from any thread, at any time).
void SetButtonPrompts(const std::string& pack);
void ShowPlayStationPrompts(bool on);
// On the main thread, each frame: changes them when wanted, once RenderThread is idle. Called at
// the frame's hand-over (live_surfaces.cpp) and, for the menus, which have none, at the game's
// tick (game_speed.cpp).
void ButtonPromptsFrame();

}  // namespace rt
