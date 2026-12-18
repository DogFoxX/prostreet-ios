// Checksums of the game's career files (docs/SAVES.md), as the game makes them:
// - the digest at 0x38 (sub_825EE4B8): MD5 of everything after it, then seven more,
//   each the MD5 of the one before; the 128 bytes as a little-endian number to the
//   power of kExponent modulo kModulus; the first 16 bytes of that.
// - three CRCs at 0x10: the second header (0x1C), the data (0x38), and the first
//   0x18 bytes, which have the other two.
#include "save_check.h"

#include <cmath>
#include <cstring>

namespace ps {
namespace {

constexpr size_t kHeader = 0x1C, kData = 0x38, kDigest = 16;
constexpr int kWords = 32;

// The game's own numbers (82069D08 and 82069C88), lowest word first.
constexpr uint32_t kExponent[kWords] = {
    0x2E1368A9, 0x94737E87, 0x75B7CE6C, 0x15FADA02, 0xB33D3D61, 0xDF37CF31, 0x11CF864C, 0xD5F73222,
    0x76EF1FE1, 0x9EFCC9D6, 0xCF707D29, 0xA648F621, 0x750EE3CB, 0xB434FCD4, 0x5F13FE6F, 0x0FE61923,
    0xAC459766, 0x04BA0E6B, 0xCBF48330, 0xEA1FC12C, 0xA1C82F9E, 0x594FD1F2, 0x39D4FEA5, 0x6CA16C25,
    0xA0D26B29, 0x7EAD212F, 0x0FCAAC4A, 0xEAEB6158, 0x9C4BAB03, 0x345F8BA1, 0x6773D1B3, 0x65BF1A6E};
constexpr uint32_t kModulus[kWords] = {
    0x6BD3C4F7, 0x2E7B5B03, 0x0A9F280F, 0x1D5F5BD1, 0x314D8B01, 0xCCA7D000, 0xEFBD3485, 0x5A572BDB,
    0xB5FCF5C9, 0xFB50CB81, 0xEE436EF1, 0xA3CCF171, 0xA9EAF625, 0xA8EBEF4B, 0xF1F666EE, 0x9FA85616,
    0x24335BDC, 0xA1B01790, 0x79AA4395, 0xA04D24AE, 0x01324260, 0xB2FFE1C9, 0x4D374864, 0xBA6F781C,
    0xC844AF6C, 0xB6C13DD4, 0x9AC28536, 0x5FD9F92B, 0x26CF05D8, 0xCEDDB79C, 0xAEC9DF53, 0xAD4B221E};

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void PutBe32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); }

uint32_t Crc(const uint8_t* p, size_t n) {
  uint32_t r = ~Be32(p);
  for (size_t i = 4; i < n; i++) {
    uint32_t t = r & 0xFF000000;
    for (int b = 0; b < 8; b++) t = t & 0x80000000 ? t << 1 ^ 0x04C11DB7 : t << 1;
    r = (r << 8 | p[i]) ^ t;
  }
  return ~r;
}

void Md5(const uint8_t* p, size_t n, uint8_t out[16]) {
  static const uint8_t shift[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
  uint32_t k[64], h[4] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
  for (int i = 0; i < 64; i++) k[i] = uint32_t(int64_t(std::fabs(std::sin(double(i + 1))) * 4294967296.0));
  std::vector<uint8_t> tail(p + n / 64 * 64, p + n);
  tail.push_back(0x80);
  while (tail.size() % 64 != 56) tail.push_back(0);
  for (int i = 0; i < 8; i++) tail.push_back(uint8_t(uint64_t(n) * 8 >> (8 * i)));
  auto block = [&](const uint8_t* b) {
    uint32_t m[16], v[4];
    memcpy(m, b, 64);  // (little-endian, as every host here is)
    memcpy(v, h, 16);
    for (int i = 0; i < 64; i++) {
      const uint32_t x = v[1], y = v[2], z = v[3];
      uint32_t f = i < 16 ? (x & y) | (~x & z) : i < 32 ? (z & x) | (~z & y) : i < 48 ? x ^ y ^ z : y ^ (x | ~z);
      int g = i < 16 ? i : i < 32 ? (5 * i + 1) & 15 : i < 48 ? (3 * i + 5) & 15 : (7 * i) & 15;
      f += v[0] + k[i] + m[g];
      const int s = shift[i / 16 * 4 + i % 4];
      v[0] = z, v[3] = y, v[2] = x, v[1] = x + (f << s | f >> (32 - s));
    }
    for (int i = 0; i < 4; i++) h[i] += v[i];
  };
  for (size_t i = 0; i + 64 <= n; i += 64) block(p + i);
  for (size_t i = 0; i < tail.size(); i += 64) block(&tail[i]);
  memcpy(out, h, 16);
}

// Numbers below the modulus, kWords words.
bool NotBelowModulus(const uint32_t* a) {
  for (int i = kWords - 1; i >= 0; i--)
    if (a[i] != kModulus[i]) return a[i] > kModulus[i];
  return true;
}
void LessModulus(uint32_t* a) {
  uint64_t borrow = 0;
  for (int i = 0; i < kWords; i++) {
    uint64_t t = uint64_t(a[i]) - kModulus[i] - borrow;
    a[i] = uint32_t(t), borrow = t >> 63;
  }
}
// r = a * b / 2^1024 (Montgomery).
void Multiply(const uint32_t* a, const uint32_t* b, uint32_t* r) {
  uint32_t inverse = 1;  // -1 / modulus, modulo 2^32
  for (int i = 0; i < 5; i++) inverse *= 2 - kModulus[0] * inverse;
  inverse = 0u - inverse;
  uint32_t t[kWords + 2] = {};
  for (int i = 0; i < kWords; i++) {
    uint64_t c = 0;
    for (int j = 0; j < kWords; j++) c += uint64_t(a[j]) * b[i] + t[j], t[j] = uint32_t(c), c >>= 32;
    c += t[kWords], t[kWords] = uint32_t(c), t[kWords + 1] = uint32_t(c >> 32);
    const uint32_t m = t[0] * inverse;
    c = (uint64_t(m) * kModulus[0] + t[0]) >> 32;
    for (int j = 1; j < kWords; j++) c += uint64_t(m) * kModulus[j] + t[j], t[j - 1] = uint32_t(c), c >>= 32;
    c += t[kWords], t[kWords - 1] = uint32_t(c), t[kWords] = t[kWords + 1] + uint32_t(c >> 32);
  }
  if (t[kWords] || NotBelowModulus(t)) LessModulus(t);
  memcpy(r, t, kWords * 4);
}

void Digest(const uint8_t* p, size_t n, uint8_t out[kDigest]) {
  uint8_t chain[128];
  Md5(p, n, chain);
  for (int i = 16; i < 128; i += 16) Md5(chain + i - 16, 16, chain + i);
  uint32_t x[kWords], r[kWords], square[kWords] = {1}, one[kWords] = {1};
  memcpy(x, chain, sizeof x);
  for (int i = 0; i < 2 * 1024; i++) {  // 2^2048 modulo the modulus
    const uint32_t top = square[kWords - 1] >> 31;
    for (int j = kWords - 1; j > 0; j--) square[j] = square[j] << 1 | square[j - 1] >> 31;
    square[0] <<= 1;
    if (top || NotBelowModulus(square)) LessModulus(square);
  }
  Multiply(x, square, x);
  Multiply(one, square, r);
  for (int i = 1023; i >= 0; i--) {
    Multiply(r, r, r);
    if (kExponent[i / 32] >> (i % 32) & 1) Multiply(r, x, r);
  }
  Multiply(r, one, r);
  memcpy(out, r, kDigest);
}

bool Sized(const std::vector<uint8_t>& d) {
  return d.size() > kData + kDigest && !memcmp(d.data(), "MC02", 4) && Be32(&d[4]) == d.size() &&
         Be32(&d[8]) == kData - kHeader && Be32(&d[12]) == d.size() - kData;
}

}  // namespace

void SetCareerChecksums(std::vector<uint8_t>& d) {
  if (!Sized(d)) return;
  Digest(&d[kData + kDigest], d.size() - kData - kDigest, &d[kData]);
  PutBe32(&d[0x10], Crc(&d[kHeader], kData - kHeader));
  PutBe32(&d[0x14], Crc(&d[kData], d.size() - kData));
  PutBe32(&d[0x18], Crc(d.data(), 0x18));
}

bool CareerChecksumsOk(const std::vector<uint8_t>& d) {
  if (!Sized(d)) return false;
  std::vector<uint8_t> right = d;
  SetCareerChecksums(right);
  return right == d;
}

}  // namespace ps
