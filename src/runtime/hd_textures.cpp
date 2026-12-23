// HD pictures for the game's textures (hd_textures.h).
//
// sub_8225CA90 makes a texture's D3D header when its pack is in memory, and
// sub_8225CC78 waits for the GPU and gives the header back. In between, the header
// is changed to a picture of our own in physical memory: plain rows (not tiled),
// with all its mip levels. A texture's record (the game's TextureInfo):
//   +0 its platform part (+24 the D3D header, its fetch constant at +28), +12 name
//   hash, +40 u16 width, +42 u16 height, +76 its texture pack (+16 name hash)
#include "hd_textures.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "rt.h"
#include "watch.h"

namespace {

// ---- zlib streams ----
// (A decoder of our own: the desktop host has no zlib.)
class Inflate {
 public:
  Inflate(const uint8_t* in, size_t n, uint8_t* out, size_t size)
      : in_(in), end_(in + n), out_(out), size_(size) {}

  // True when the stream held exactly `size` bytes.
  bool Run() {
    if (end_ - in_ < 2) return false;
    in_ += 2;  // (zlib's header)
    for (bool last = false; !last;) {
      last = Bits(1);
      uint32_t type = Bits(2);
      bool ok = type == 0 ? Stored() : type == 1 ? Fixed() : type == 2 && Dynamic();
      if (!ok || over_) return false;
    }
    return at_ == size_;
  }

 private:
  static constexpr int kFast = 10;
  struct Huffman {
    uint16_t fast[1 << kFast];  // length << 12 | symbol, 0: longer than kFast
    uint16_t count[16], symbol[288];
  };

  void Fill() {
    while (have_ <= 24) {
      if (in_ < end_) hold_ |= uint32_t(*in_++) << have_;
      else if (++past_ > 4) over_ = true;  // (a few zero bytes past the end are fine)
      have_ += 8;
    }
  }
  uint32_t Bits(int n) {
    if (have_ < n) Fill();
    uint32_t v = hold_ & ((1u << n) - 1);
    hold_ >>= n, have_ -= n;
    return v;
  }

  static bool Build(Huffman& h, const uint8_t* lengths, int n) {
    memset(&h, 0, sizeof h);
    for (int i = 0; i < n; i++) h.count[lengths[i]]++;
    h.count[0] = 0;
    uint16_t offs[16] = {}, code[16] = {};
    int left = 1;
    for (int l = 1; l < 16; l++) {
      left = left * 2 - h.count[l];
      if (left < 0) return false;
      offs[l] = uint16_t(offs[l - 1] + h.count[l - 1]);
      code[l] = uint16_t((code[l - 1] + h.count[l - 1]) << 1);
    }
    for (int i = 0; i < n; i++) {
      int l = lengths[i];
      if (!l) continue;
      h.symbol[offs[l]++] = uint16_t(i);
      uint32_t c = code[l]++, r = 0;
      if (l > kFast) continue;
      for (int b = 0; b < l; b++) r |= ((c >> b) & 1) << (l - 1 - b);
      for (; r < (1u << kFast); r += 1u << l) h.fast[r] = uint16_t(l << 12 | i);
    }
    return true;
  }
  int Symbol(const Huffman& h) {
    if (have_ < 15) Fill();
    if (uint16_t f = h.fast[hold_ & ((1 << kFast) - 1)]) {
      hold_ >>= f >> 12, have_ -= f >> 12;
      return f & 0xFFF;
    }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
      code |= (hold_ >> (l - 1)) & 1;
      int count = h.count[l];
      if (code - count < first) {
        hold_ >>= l, have_ -= l;
        return h.symbol[index + (code - first)];
      }
      index += count, first = (first + count) << 1, code <<= 1;
    }
    return -1;
  }

  bool Stored() {
    int drop = have_ & 7;
    hold_ >>= drop, have_ -= drop;
    uint32_t n = Bits(16), inverse = Bits(16);
    if ((n ^ inverse) != 0xFFFF || n > size_ - at_) return false;
    for (; n && have_; n--) out_[at_++] = uint8_t(Bits(8));
    if (n > size_t(end_ - in_)) return false;
    memcpy(out_ + at_, in_, n);
    at_ += n, in_ += n;
    return true;
  }
  bool Fixed() {
    uint8_t l[288 + 30];
    for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    for (int i = 0; i < 30; i++) l[288 + i] = 5;
    return Build(lit_, l, 288) && Build(dist_, l + 288, 30) && Codes();
  }
  bool Dynamic() {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint32_t nlit = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
    if (nlit > 286 || ndist > 30) return false;
    uint8_t l[320] = {};
    for (uint32_t i = 0; i < ncode; i++) l[order[i]] = uint8_t(Bits(3));
    if (!Build(lit_, l, 19)) return false;
    uint8_t lengths[320] = {};
    for (uint32_t i = 0; i < nlit + ndist;) {
      int s = Symbol(lit_);
      if (s < 0 || over_) return false;
      if (s < 16) {
        lengths[i++] = uint8_t(s);
        continue;
      }
      if (s == 16 && !i) return false;
      uint8_t v = s == 16 ? lengths[i - 1] : 0;
      uint32_t n = s == 16 ? 3 + Bits(2) : s == 17 ? 3 + Bits(3) : 11 + Bits(7);
      if (i + n > nlit + ndist) return false;
      while (n--) lengths[i++] = v;
    }
    return Build(lit_, lengths, int(nlit)) && Build(dist_, lengths + nlit, int(ndist)) && Codes();
  }
  bool Codes() {
    static const uint16_t lenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t distBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t distExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
      int s = Symbol(lit_);
      if (s < 0 || over_) return false;
      if (s < 256) {
        if (at_ >= size_) return false;
        out_[at_++] = uint8_t(s);
        continue;
      }
      if (s == 256) return true;
      s -= 257;
      if (s >= 29) return false;
      uint32_t n = lenBase[s] + Bits(lenExtra[s]);
      int d = Symbol(dist_);
      if (d < 0 || d >= 30) return false;
      uint32_t back = distBase[d] + Bits(distExtra[d]);
      if (back > at_ || n > size_ - at_) return false;
      uint8_t* to = out_ + at_;
      at_ += n;
      if (back >= n) memcpy(to, to - back, n);
      else for (; n; n--, to++) *to = to[-int(back)];
    }
  }

  const uint8_t *in_, *end_;
  uint8_t* out_;
  size_t size_, at_ = 0;
  uint32_t hold_ = 0;
  int have_ = 0, past_ = 0;
  bool over_ = false;
  Huffman lit_, dist_;
};

// ---- the packs ----

struct Entry {  // (as in the file, little-endian)
  uint32_t name, pack;
  uint16_t width, height, gameWidth, gameHeight, format, levels;
  uint32_t offset, stored, size, unused[2];
};
static_assert(sizeof(Entry) == 40);

// Guest memory for the pictures. The game has 438 of the 512 MiB of physical
// memory at most; a texture that doesn't fit any more stays the game's own. The
// liveries of 8 cars fit in their part, so the HUD (loaded after them) does too.
constexpr uint32_t kMaxBytes = 64u << 20, kMaxLiveries = 46u << 20;

struct Pack {
  const char* title;
  FILE* file = nullptr;
  std::vector<Entry> entries;  // by name, then pack
  uint32_t used = 0;           // textures given an HD picture in this session
  uint32_t bytes = 0, most = kMaxBytes;  // of guest memory
};
Pack g_packs[2] = {{"HD UI"}, {"HD Liveries"}};

struct Picture {
  uint32_t addr, bytes;
  Pack* pack;
};
std::mutex g_mu;
std::unordered_map<uint32_t, Picture> g_pictures;  // by the D3D header's address
uint32_t g_bytes = 0, g_peak = 0;

constexpr uint32_t kDxt5 = 20, kAlphaOnly = 59;  // (59: DXT5A)

void Open(Pack& p, const std::string& path) {
  if (p.file) fclose(p.file);
  p.file = nullptr;
  p.entries.clear();
  p.used = p.bytes = 0;
  if (path.empty()) return;
  uint32_t head[4] = {};
  p.file = fopen(path.c_str(), "rb");
  bool ok = p.file && fread(head, sizeof head, 1, p.file) == 1 && !memcmp(head, "PSTX", 4) && head[1] == 1 && head[2] < 4096;
  if (ok) {
    p.entries.resize(head[2]);
    ok = fread(p.entries.data(), sizeof(Entry), head[2], p.file) == head[2];
  }
  if (!ok) {
    PS_LOG("mods", "%s: can't read %s", p.title, path.c_str());
    p.entries.clear();
    return;
  }
  PS_LOG("mods", "on: %s (%zu textures)", p.title, p.entries.size());
}

const Entry* Find(const Pack& p, uint32_t name, uint32_t pack) {
  auto e = std::lower_bound(p.entries.begin(), p.entries.end(), name, [](const Entry& x, uint32_t n) { return x.name < n; });
  for (; e != p.entries.end() && e->name == name; ++e)
    if (!e->pack || e->pack == pack) return &*e;
  return nullptr;
}

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
uint32_t Blocks(uint32_t texels) { return std::max((texels + 3) / 4, 1u); }

// Bytes of a level in guest memory: rows of 256 bytes or a multiple; levels 1 and
// up in whole 32x32 blocks and pages (src/gpu/texture.cpp, StorageOf).
uint32_t RowBytes(uint32_t width, uint32_t block, bool base) {
  uint32_t b = Blocks(width);
  return AlignUp((base ? b : AlignUp(b, 32)) * block, 256);
}
uint32_t LevelBytes(uint32_t width, uint32_t height, uint32_t block, bool base) {
  uint32_t rows = Blocks(height);
  return AlignUp(RowBytes(width, block, base) * (base ? rows : AlignUp(rows, 32)), 4096);
}

bool ReadPicture(Pack& p, const Entry& e, std::vector<uint8_t>& out) {
  std::vector<uint8_t> in(e.stored);
  if (fseek(p.file, long(e.offset), SEEK_SET) || fread(in.data(), 1, in.size(), p.file) != in.size()) return false;
  out.resize(e.size);
  return std::make_unique<Inflate>(in.data(), in.size(), out.data(), out.size())->Run();
}

uint32_t BlockBytes(const Entry& e) { return e.format == kDxt5 ? 16 : 8; }

uint32_t PictureBytes(const Entry& e) {
  uint32_t bytes = LevelBytes(e.width, e.height, BlockBytes(e), true);
  for (uint32_t i = 1; i < e.levels; i++) bytes += LevelBytes(e.width >> i, e.height >> i, BlockBytes(e), false);
  return bytes;
}

// The picture in guest memory of its own (PictureBytes); 0 if it can't be.
uint32_t Load(Pack& p, const Entry& e, uint32_t bytes) {
  std::vector<uint8_t> data;
  if (!ReadPicture(p, e, data)) {
    PS_LOG("mods", "%s: error: picture %08X is damaged", p.title, e.name);
    return 0;
  }
  const uint32_t addr = rt::AllocTop(bytes), block = BlockBytes(e);
  if (!addr) return 0;
  rt::WatchHostWrite(addr, bytes);
  uint32_t at = addr;
  const uint8_t* src = data.data();
  for (uint32_t i = 0; i < e.levels; i++) {
    const uint32_t w = std::max(e.width >> i, 1), h = std::max(e.height >> i, 1);
    const uint32_t row = Blocks(w) * block, step = RowBytes(w, block, !i);
    for (uint32_t y = 0; y < Blocks(h); y++, src += row) memcpy(rt::Host(at + y * step), src, row);
    at += LevelBytes(w, h, block, !i);
  }
  return addr;
}

// A fetch constant changed to the picture's place, size, levels and format; the game's
// filters, wrapping and channel order stay.
void PointAt(uint32_t fetch[6], const Entry& e, uint32_t addr) {
  const uint32_t high = fetch[1] & 0xE0000000;
  const uint32_t mips = e.levels > 1 ? addr + LevelBytes(e.width, e.height, BlockBytes(e), true) : 0;
  fetch[0] = (fetch[0] & 0x003FFFFF) | (AlignUp(e.width, 32) / 32) << 22;  // (the top bit: not tiled)
  fetch[1] = high | (addr & 0x1FFFF000) | (fetch[1] & 0xF00) | e.format;   // (byte order as it is)
  fetch[2] = (e.width - 1u) | (e.height - 1u) << 13;
  fetch[4] = (fetch[4] & ~0x3FCu) | (e.levels - 1u) << 6;
  fetch[5] = (fetch[5] & 0x7FF) | (mips ? high | (mips & 0x1FFFF000) : 0);  // (levels not packed)
}

// ---- the button prompts ----
// The game's icons of the controller's buttons are the Xbox's. For a PlayStation
// controller their headers are pointed at that one's, and back for another controller.
// The pictures stay in memory for the session (1 MiB): the change is only the headers'.
Pack g_buttons{"PlayStation button prompts"};
std::unordered_map<const Entry*, uint32_t> g_buttonPictures;  // their places
struct Button {
  uint32_t xbox[6], playStation[6];  // fetch constants
};
std::unordered_map<uint32_t, Button> g_shownButtons;  // by the D3D header's address
std::atomic<bool> g_playStation{false};               // wanted
std::atomic<bool> g_playStationShown{false};

void ShowButton(uint32_t header, const Button& b, bool playStation) {
  for (int i = 0; i < 6; i++) rt::St32(header + 28 + 4 * i, (playStation ? b.playStation : b.xbox)[i]);
}

// A texture the game has just made: whether it is one of its button icons.
bool GiveButton(uint32_t header, uint32_t name, uint32_t pack, uint32_t width, uint32_t height) {
  const Entry* e = Find(g_buttons, name, pack);
  if (!e || e->gameWidth != width || e->gameHeight != height) return false;
  Button b;
  for (int i = 0; i < 6; i++) b.playStation[i] = b.xbox[i] = rt::Ld32(header + 28 + 4 * i);
  if ((b.xbox[0] & 3) != 2 || ((b.xbox[5] >> 9) & 3) != 1) return false;  // (not a 2D texture)
  uint32_t& addr = g_buttonPictures[e];
  if (!addr) addr = Load(g_buttons, *e, PictureBytes(*e));
  if (!addr) return false;
  PointAt(b.playStation, *e, addr);
  b.playStation[3] = (b.playStation[3] & ~0x1FFEu) | 0x688 << 1;  // (red, green, blue, alpha: DXT5's order)
  g_shownButtons[header] = b;
  if (g_playStationShown) ShowButton(header, b, true);
  return true;
}

void Drop(uint32_t header) {
  auto it = g_pictures.find(header);
  if (it == g_pictures.end()) return;
  g_bytes -= it->second.bytes;
  it->second.pack->bytes -= it->second.bytes;
  rt::Free(it->second.addr);
  g_pictures.erase(it);
}

void Give(uint32_t texture) {
  const uint32_t platform = rt::Ld32(texture), header = platform ? rt::Ld32(platform + 24) : 0;
  if (!header) return;
  std::lock_guard<std::mutex> l(g_mu);
  Drop(header);
  g_shownButtons.erase(header);
  const uint32_t owner = rt::Ld32(texture + 76), name = rt::Ld32(texture + 12);
  const uint32_t width = rt::Ld16(texture + 40), height = rt::Ld16(texture + 42);
  if (GiveButton(header, name, owner ? rt::Ld32(owner + 16) : 0, width, height)) return;
  for (Pack& p : g_packs) {
    if (p.entries.empty()) continue;
    const Entry* e = Find(p, name, owner ? rt::Ld32(owner + 16) : 0);
    if (!e || e->gameWidth != width || e->gameHeight != height) continue;
    uint32_t fetch[6];
    for (int i = 0; i < 6; i++) fetch[i] = rt::Ld32(header + 28 + 4 * i);
    if ((fetch[0] & 3) != 2 || ((fetch[5] >> 9) & 3) != 1) return;  // (not a 2D texture)

    const uint32_t bytes = PictureBytes(*e);
    if (g_bytes + bytes > kMaxBytes || p.bytes + bytes > p.most) {
      static int told = 0;
      if (told++ < 8) PS_LOG("mods", "%s: no room for %08X (%u KiB), the game's own stays", p.title, name, bytes >> 10);
      return;
    }
    const uint32_t addr = Load(p, *e, bytes);
    if (!addr) return;
    PointAt(fetch, *e, addr);
    if (e->format == kAlphaOnly) {  // white, and the picture's only channel as alpha
      uint32_t from = (fetch[3] >> 1) & 0xFFF, to = 0;
      for (int c = 0; c < 12; c += 3) {
        uint32_t s = (from >> c) & 7;
        to |= (s < 3 ? 5u : s == 3 ? 0u : s) << c;
      }
      fetch[3] = (fetch[3] & ~0x1FFEu) | to << 1;
    }
    for (int i = 0; i < 6; i++) rt::St32(header + 28 + 4 * i, fetch[i]);

    g_pictures[header] = {addr, bytes, &p};
    g_bytes += bytes;
    p.bytes += bytes;
    if (!p.used++) PS_LOG("mods", "%s: first texture %08X, %ux%u for %ux%u", p.title, name, e->width, e->height, width, height);
    if (g_bytes > g_peak + (8u << 20)) {
      g_peak = g_bytes;
      PS_LOG("mods", "HD pictures: %zu in %u MiB", g_pictures.size(), g_bytes >> 20);
    }
    return;
  }
}

bool On() { return !g_packs[0].entries.empty() || !g_packs[1].entries.empty() || !g_buttons.entries.empty(); }

}  // namespace

void rt::SetHdTextures(const std::string& uiPack, const std::string& liveriesPack) {
  std::lock_guard<std::mutex> l(g_mu);
  g_pictures.clear();  // (the last session's guest memory is gone)
  g_bytes = g_peak = 0;
  g_packs[1].most = kMaxLiveries;
  Open(g_packs[0], uiPack);
  Open(g_packs[1], liveriesPack);
}

void rt::SetButtonPrompts(const std::string& pack) {
  std::lock_guard<std::mutex> l(g_mu);
  g_shownButtons.clear();
  g_buttonPictures.clear();
  g_playStationShown = g_playStation.load();
  Open(g_buttons, pack);
}

void rt::ShowPlayStationPrompts(bool on) { g_playStation = on; }

void rt::ButtonPromptsFrame() {
  const bool on = g_playStation;
  if (on == g_playStationShown) return;
  constexpr uint32_t kFrameFlag = 0x82C31FCC;  // RenderThread has a frame (waits.cpp): it reads the headers
  if (rt::Atom32(kFrameFlag).load(std::memory_order_acquire)) return;
  std::lock_guard<std::mutex> l(g_mu);
  g_playStationShown = on;
  for (const auto& [header, b] : g_shownButtons) ShowButton(header, b, on);
  PS_INFO("input", "the game's button prompts: %s (%zu)", on ? "PlayStation" : "Xbox", g_shownButtons.size());
}

PPC_FUNC_IMPL(__imp__sub_8225CA90);
PPC_FUNC(sub_8225CA90) {
  const uint32_t texture = ctx.r3.u32;
  __imp__sub_8225CA90(ctx, base);
  if (On()) Give(texture);
}

PPC_FUNC_IMPL(__imp__sub_8225CC78);
PPC_FUNC(sub_8225CC78) {
  const uint32_t platform = rt::Ld32(ctx.r3.u32), header = platform ? rt::Ld32(platform + 24) : 0;
  if (header && On()) {  // (before the game gives it back: no change to it after that)
    std::lock_guard<std::mutex> l(g_mu);
    g_shownButtons.erase(header);
  }
  __imp__sub_8225CC78(ctx, base);  // (waits until the GPU is done with it)
  if (header && On()) {
    std::lock_guard<std::mutex> l(g_mu);
    Drop(header);
  }
}

#ifndef __APPLE__
// Desktop tests: PS_MODS="hdui,hdliveries", the packs in PS_HD_DIR (assets/mods).
static const bool g_fromEnvironment = [] {
  const char *e = getenv("PS_MODS"), *d = getenv("PS_HD_DIR");
  if (!e) return false;
  const std::string s = "," + std::string(e) + ",", dir = d ? d : "assets/mods";
  rt::SetHdTextures(s.find(",hdui,") != s.npos ? dir + "/hdui.pak" : "",
                    s.find(",hdliveries,") != s.npos ? dir + "/hdliveries.pak" : "");
  return true;
}();
// PS_BUTTONS="<seconds>:<1 PlayStation, 0 Xbox>,...": the prompts (out/mods/psbuttons.pak).
static const bool g_buttonsFromEnvironment = [] {
  const char* e = getenv("PS_BUTTONS");
  if (!e) return false;
  rt::SetButtonPrompts("out/mods/psbuttons.pak");
  std::thread([s = std::string(e)] {
    const auto start = std::chrono::steady_clock::now();
    for (size_t at = 0; at < s.size();) {
      const size_t end = std::min(s.find(',', at), s.size()), colon = s.find(':', at);
      if (colon >= end) break;
      std::this_thread::sleep_until(start + std::chrono::seconds(atoi(s.c_str() + at)));
      rt::ShowPlayStationPrompts(s[colon + 1] == '1');
      at = end + 1;
    }
  }).detach();
  return true;
}();
#endif
