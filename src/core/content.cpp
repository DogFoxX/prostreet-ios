#include "posix_compat.h"
#include "content.h"
#include "known_dlc.h"
#include "save_check.h"


#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

#include "iso.h"
#include "log.h"
#include "profiles.h"
#include "racedays.h"
#include "zip.h"

namespace fs = std::filesystem;

namespace ps {
namespace {
constexpr size_t kStfsHeaderBytes = 0x1800;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

std::string Utf16BeToUtf8(const uint8_t* p, size_t bytes) {
  std::string out;
  for (size_t i = 0; i + 1 < bytes; i += 2) {
    uint32_t c = (uint32_t)p[i] << 8 | p[i + 1];
    if (c == 0) break;
    if (c >= 0xD800 && c < 0xDC00 && i + 3 < bytes) {
      uint32_t lo = (uint32_t)p[i + 2] << 8 | p[i + 3];
      if (lo >= 0xDC00 && lo < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
        i += 2;
      }
    }
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
  }
  return out;
}

std::string Trim(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && s[i] == ' ') i++;
  return s.substr(i);
}

bool IsGameDlc(const StfsHeader& h) { return h.titleId == kTitleId && h.contentType == 0x2; }
}  // namespace

bool ParseStfsHeader(const uint8_t* d, size_t n, StfsHeader* out) {
  if (n < 0x491) return false;
  if (memcmp(d, "LIVE", 4) && memcmp(d, "PIRS", 4) && memcmp(d, "CON ", 4)) return false;
  out->magic.assign(reinterpret_cast<const char*>(d), 4);
  out->contentType = be32(d + 0x344);
  out->titleId = be32(d + 0x360);
  out->displayName = Trim(Utf16BeToUtf8(d + 0x411, 0x80));
  return true;
}

bool ReadStfsHeader(const std::string& path, StfsHeader* out) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[kStfsHeaderBytes];
  size_t n = fread(buf, 1, sizeof buf, f);
  fclose(f);
  return ParseStfsHeader(buf, n, out);
}

std::string SafeFolderName(const std::string& name) {
  std::string s;
  for (char c : name) s += (strchr("/\\:*?\"<>|", c) || (unsigned char)c < 0x20) ? '_' : c;
  s = Trim(s);
  while (!s.empty() && s.front() == '.') s.erase(s.begin());
  return s.empty() ? "DLC" : s;
}

std::vector<DlcPackage> ScanDlc(const std::string& dir) {
  std::vector<DlcPackage> out;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return out;
  for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
       it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec) || it->file_size(ec) < kStfsHeaderBytes) continue;
    StfsHeader h;
    std::string p = it->path().string();
    if (!ReadStfsHeader(p, &h) || !IsGameDlc(h) || !FindSupportedDlc(p, h.displayName)) continue;
    out.push_back({h.displayName.empty() ? it->path().filename().string() : h.displayName, p, it->file_size(ec)});
  }
  std::sort(out.begin(), out.end(), [](const DlcPackage& a, const DlcPackage& b) { return a.name < b.name; });
  return out;
}

std::vector<std::string> ImportDlcZip(const std::string& zipPath, const std::string& dlcDir, std::string* err,
                                      const std::function<void(double)>& progress, bool* cokeZero) {
  std::vector<std::string> names;
  if (cokeZero) *cokeZero = false;
  auto z = ZipReader::Open(zipPath, err);
  if (!z) return names;
  struct Pick { const ZipReader::Entry* e; std::string name; };
  std::vector<Pick> picks;
  uint64_t total = 0;
  for (const auto& e : z->entries()) {
    if (e.isDir() || e.size < kStfsHeaderBytes) continue;
    auto head = z->ReadPrefix(e, kStfsHeaderBytes);
    StfsHeader h;
    if (!ParseStfsHeader(head.data(), head.size(), &h) || !IsGameDlc(h)) continue;
    if (!FindSupportedDlc(e.name, h.displayName)) {
      if (cokeZero && IsCokeZeroDlc(e.name, h.displayName)) *cokeZero = true;
      PS_LOG("dlc", "import: '%s' skipped, not supported", h.displayName.c_str());
      continue;
    }
    picks.push_back({&e, h.displayName.empty() ? "DLC" : h.displayName});
    total += e.size;
  }
  if (picks.empty()) return names;  // (the caller says none was found)
  uint64_t base = 0;
  for (const Pick& p : picks) {
    std::string leaf = p.e->name.substr(p.e->name.find_last_of('/') + 1);
    fs::path folder = fs::path(dlcDir) / SafeFolderName(p.name);
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::string dst = (folder / leaf).string();
    std::string tmp = dst + ".part";
    std::string e2;
    bool ok = z->ExtractTo(*p.e, tmp, &e2, [&](uint64_t done) {
      if (progress && total) progress(double(base + done) / double(total));
    });
    if (!ok) {
      if (err) *err = p.name + ": " + e2;
      PS_LOG("dlc", "import of '%s' failed: %s", p.name.c_str(), e2.c_str());
      continue;
    }
    fs::rename(tmp, dst, ec);
    base += p.e->size;
    names.push_back(p.name);
    PS_LOG("dlc", "imported '%s' -> %s", p.name.c_str(), dst.c_str());
  }
  return names;
}

// ---------------------------------------------------------------- saves

// The game's save files (Xbox 360, big-endian, "MC02" header); see docs/SAVES.md.
// - save/ALIAS_<NAME>/ALIAS_<NAME>: the profile; the alias is a NUL-terminated
//   string at offset 0x30 (the game keeps it in capitals).
// - save/CAREER_<NN>/CAREER_<NN>: a tree of nodes, each starting 8 bytes past a
//   16-byte boundary: [u32 key][u32 size][u8 kind][3 filler][payload]. Kind 1 is
//   a container whose children start 16 bytes in; kind 0 is a value (a u32 at +12
//   when size is 4). The next node is at align16(node + 8 + 8 + size + 11) - 8.
//   Containers are keyed by object type: 0x885B4DDC is the career (child 25 is
//   the bank, the cash the career screen shows) and 0x3B309E09 the progress
//   block (raw; the u32 at +0x230 is the race day being played, 0 when none).
namespace {
uint32_t Be32(const std::vector<uint8_t>& d, size_t o) {
  return o + 4 <= d.size() ? (uint32_t)d[o] << 24 | (uint32_t)d[o + 1] << 16 | (uint32_t)d[o + 2] << 8 | d[o + 3] : 0;
}

std::vector<uint8_t> ReadAll(const fs::path& file) {
  std::ifstream f(file, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// The container node of that type, or 0.
size_t FindContainer(const std::vector<uint8_t>& d, uint32_t type) {
  for (size_t p = 0x38; p + 16 <= d.size(); p += 16)
    if (Be32(d, p) == type && d[p + 8] == 1 && Be32(d, p + 4) < d.size()) return p;
  return 0;
}

size_t NextNode(size_t p, uint32_t size) { return ((p + 8 + size + 27) & ~size_t(15)) - 8; }

std::string ReadAlias(const fs::path& file) {
  std::vector<uint8_t> d = ReadAll(file);
  if (d.size() < 0x50 || memcmp(d.data(), "MC02", 4) != 0) return {};
  std::string name;
  for (size_t i = 0x30; i < 0x50 && d[i]; i++) {
    if (d[i] < 0x20 || d[i] > 0x7E) return {};
    name += (char)d[i];
  }
  return name;
}

// Where the career's bank is in its file, or 0.
size_t FindBank(const std::vector<uint8_t>& d) {
  size_t career = FindContainer(d, 0x885B4DDC);
  if (!career) return 0;
  size_t end = std::min(career + 8 + Be32(d, career + 4), d.size()), p = career + 16;
  for (int i = 0; i < 25 && p + 16 <= end; i++) p = NextNode(p, Be32(d, p + 4));
  return p + 16 <= end && Be32(d, p + 4) == 4 && d[p + 8] == 0 ? p + 12 : 0;
}

void ReadCareer(const fs::path& file, SaveSummary* s) {
  std::vector<uint8_t> d = ReadAll(file);
  if (d.size() < 0x100 || memcmp(d.data(), "MC02", 4) != 0) return;
  if (size_t bank = FindBank(d)) s->cash = (int32_t)Be32(d, bank);
  if (size_t progress = FindContainer(d, 0x3B309E09); progress && Be32(d, progress + 4) > 0x234) {
    uint32_t hub = Be32(d, progress + 0x230);
    s->inRaceDay = hub != 0;
    for (const RaceDayName& r : kRaceDays)
      if (r.key == hub) s->raceDay = *r.org ? std::string(r.org) + " | " + r.title : r.title;
  }
}

// The career file written last, or an empty path.
fs::path NewestCareer(const std::string& dir) {
  std::error_code ec;
  fs::path career;
  fs::file_time_type newest{};
  for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec) || !it->path().extension().empty()) continue;
    auto t = it->last_write_time(ec);
    if (it->path().filename().string().rfind("CAREER_", 0) == 0 && (career.empty() || t > newest))
      career = it->path(), newest = t;
  }
  return career;
}
}  // namespace

bool WriteCareerCash(const std::string& dir, int64_t cash, std::string* err) {
  auto fail = [&](const char* why) {
    if (err) *err = why;
    return false;
  };
  if (cash < 0 || cash > INT32_MAX) return fail("The amount can't be used.");
  const fs::path file = NewestCareer(dir);
  if (file.empty()) return fail("There is no career yet.");
  std::vector<uint8_t> d = ReadAll(file);
  const size_t bank = FindBank(d);
  if (!bank || !CareerChecksumsOk(d)) return fail("The career save can't be read.");
  for (int i = 0; i < 4; i++) d[bank + i] = uint8_t(cash >> (24 - 8 * i));
  SetCareerChecksums(d);
  // Beside the save folder, then put in place whole. (Not in it: the game lists it.)
  const fs::path fresh = fs::path(dir).parent_path() / ".career-cash";
  std::error_code ec;
  {
    std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
    out.close();
    if (!out) {
      fs::remove(fresh, ec);
      return fail("The save couldn't be written.");
    }
  }
  fs::rename(fresh, file, ec);
  if (ec) {
    std::error_code ignored;
    fs::remove(fresh, ignored);
    return fail("The save couldn't be written.");
  }
  return true;
}

SaveSummary ReadSaveSummary(const std::string& dir) {
  SaveSummary s;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return s;
  fs::path alias;  // the most recently written
  fs::file_time_type aliasTime{};
  for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    const std::string file = it->path().filename().string();
    if (IsProfileInfo(file) || file == kProfileSettings) continue;  // (not saves)
    s.fileCount++;
    struct stat st {};
    if (stat(it->path().string().c_str(), &st) == 0) s.lastModified = std::max<int64_t>(s.lastModified, st.st_mtime);
    std::string name = it->path().filename().string();
    auto t = it->last_write_time(ec);
    if (name.rfind("ALIAS_", 0) == 0 && it->path().extension().empty() && (alias.empty() || t > aliasTime))
      alias = it->path(), aliasTime = t;
  }
  s.exists = s.fileCount > 0;
  if (!alias.empty()) {
    s.alias = ReadAlias(alias);
    if (s.alias.empty()) s.alias = alias.filename().string().substr(6);  // the folder name has it upper-cased
  }
  if (fs::path career = NewestCareer(dir); !career.empty()) ReadCareer(career, &s);
  return s;
}

}  // namespace ps
