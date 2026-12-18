#pragma once
// The HD UI and HD Liveries mods (docs/DESIGN.md, Game tab): when the game makes
// one of its textures, its header is pointed at an HD picture from the mod's pack
// (assets/mods/*.pak, made by tools/gen_textures.py). The renderer draws it like
// any other texture; what the game itself knows about the texture stays the same.
#include <string>

namespace rt {

// Before Boot: the packs' files, empty for a mod that is off.
void SetHdTextures(const std::string& uiPack, const std::string& liveriesPack);

}  // namespace rt
