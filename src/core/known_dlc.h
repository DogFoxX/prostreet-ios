#pragma once
// The DLC the app supports: the 6 packs that add something to the game (CLAUDE.md,
// "Pack cars"). Others are neither listed, imported nor loaded. Known by the package's
// file name, which an import keeps, or by its own display name. The names are the
// packages' own (their headers). Header-only: the desktop host builds without the app's
// core files.
#include <cctype>
#include <cstring>
#include <string>

namespace ps {

struct SupportedDlc {
  const char* file;  // the package's file name (its content id)
  const char* name;
  bool needsEnergizer;  // its cars are only in the Energizer pack
};

// In the order the launcher lists them.
inline const SupportedDlc kSupportedDlc[] = {
    {"D433805EECCE556D478939A670D518E898F4977C45", "Energizer Lithium Extender Pack", false},
    {"4EE3BCC5A3E2B9C15A1C880814D57068831D5ED145", "Need for Speed™ ProStreet CE", false},
    {"2BB939292096B70488F4D9FA59D1DBBACBD234E645", "2006 Bugatti Veyron 16.4", true},
    {"7AD49F49BD9F934B672B62AB52E009627B379E6A45", "McLaren F1", true},
    {"77DAC708CA6A32DC9BA0726052D6A98B243F516545", "Booster Pack Car Bundle #1", true},
    {"A475B1A28CD122439CAA7B2612BF33728AB9C96545", "Booster Pack Car Bundle #2", true},
};

// The Coca-Cola Zero Booster Pack, the Energizer pack of other regions: on the US disc
// it doesn't give the 16 Booster Pack cars. An import that finds it says so.
inline constexpr char kCokeZeroFile[] = "04DD9CBA020B18BB0BA818C65732052C1CC1DD3445";
inline constexpr char kCokeZeroMessage[] =
    "The Coca-Cola Zero Pack is not supported. The Energizer Lithium Pack replaces it.";

inline bool SameDlcFile(const std::string& path, const char* file) {
  const size_t slash = path.find_last_of("/\\");
  const char* name = path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
  if (strlen(name) != strlen(file)) return false;
  for (size_t i = 0; file[i]; i++)
    if (toupper((unsigned char)name[i]) != file[i]) return false;
  return true;
}
// The supported DLC a package (its path or file name, and its display name) is, or nullptr.
inline const SupportedDlc* FindSupportedDlc(const std::string& path, const std::string& displayName) {
  for (const SupportedDlc& d : kSupportedDlc)
    if (SameDlcFile(path, d.file) || displayName == d.name) return &d;
  return nullptr;
}
inline bool IsCokeZeroDlc(const std::string& path, const std::string& displayName) {
  return SameDlcFile(path, kCokeZeroFile) || displayName.find("Coca-Cola Zero") != std::string::npos;
}

}  // namespace ps
