#pragma once
#include <cstdint>
#include <vector>

namespace ps {

// The checksums of a career file (docs/SAVES.md, "Checksums"), which the game
// looks at before it loads one.
bool CareerChecksumsOk(const std::vector<uint8_t>& file);
// Writes them anew, after a change.
void SetCareerChecksums(std::vector<uint8_t>& file);

}  // namespace ps
