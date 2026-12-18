// The built-in mods. Most change values of the game's attribute databases
// (ATTRIBUTES, FE_ATTRIB, CARS_VAULT, GAMEPLAY), which the Coca-Cola and
// Energizer packs replace, so they are applied to whichever one the game has just
// read, before it registers it. Values are found by name (hash): a car or field
// that database doesn't have is left out, as the mods' own installer does.
//
// A database file is a VPAK: one or more vaults, each a "bin" (the data) and a
// "vlt" of chunks:
//   DatN  the records: key, class, parent, table size, table shift, entries,
//         u16 types, u16 types rounded up to even, layout; the types; the entries
//         (field, value or pointer, u16 type index, flags)
//   ExpN  the records' ids (the hash of "class/key"), type, size and place
//   PtrN  where the pointers are, and what they point to
// A record's fixed fields are in its layout in bin; the optional ones have an
// entry. Arrays start with u16 room, u16 count, u16 element size, u16.
#include "mods.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include "car_cost.h"
#include "rt.h"

namespace {

using mods::ClassDef;
using mods::FieldDef;

constexpr uint32_t kCollectionLoad = 0x8E112EB7, kClassLoad = 0x5E970CBC, kRefSpec = 0x2B936EB7;
constexpr uint8_t kInline = 0x40, kEntryArray = 0x02;
constexpr uint32_t kNone = 0xFFFFFFFF;

uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void Put16(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
void Put32(uint8_t* p, uint32_t v) { Put16(p, v >> 16), Put16(p + 2, v); }
void Add32(std::vector<uint8_t>& out, uint32_t v) {
  uint8_t b[4];
  Put32(b, v);
  out.insert(out.end(), b, b + 4);
}
uint32_t Le32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }  // (the file's own header)
void PutLe32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

const ClassDef* FindClass(uint32_t key) {
  const ClassDef* end = mods::kClassDefs + mods::kClassDefCount;
  const ClassDef* c = std::lower_bound(mods::kClassDefs, end, key, [](const ClassDef& d, uint32_t k) { return d.key < k; });
  return c != end && c->key == key ? c : nullptr;
}
const FieldDef* FindField(uint32_t cls, uint32_t field) {
  const ClassDef* c = FindClass(cls);
  if (!c) return nullptr;
  const FieldDef *b = mods::kFieldDefs + c->first, *e = b + c->count;
  const FieldDef* f = std::lower_bound(b, e, field, [](const FieldDef& d, uint32_t k) { return d.field < k; });
  return f != e && f->field == field ? f : nullptr;
}
uint32_t LayoutSize(uint32_t cls) {
  const ClassDef* c = FindClass(cls);
  uint32_t size = 0;
  for (uint32_t i = 0; c && i < c->count; i++) {
    const FieldDef& f = mods::kFieldDefs[c->first + i];
    if (!(f.flags & mods::kInLayout)) continue;
    size = std::max(size, uint32_t(f.offset) + (f.flags & mods::kArray ? 8 + uint32_t(f.size) * f.max : f.size));
  }
  return size;
}

struct Pointer {  // a PtrN entry of type 3
  uint32_t at, to;
  uint16_t section;
};

struct Entry {
  uint32_t field, value, type;  // type: the hash (the record's type list is made again)
  uint8_t flags, more;
  uint32_t to = kNone;  // where it points to in bin
};

struct Record {
  uint32_t id = 0, type = 0;
  uint32_t at = 0, size = 0;  // in the vault it was read from; unused for new ones
  bool collection = false, changed = false, gone = false;
  // Collections only.
  uint32_t key = 0, cls = 0, parent = 0;
  uint32_t shift = 0;
  uint32_t layout = kNone;
  std::vector<uint32_t> types;
  std::vector<Entry> entries;
};

struct Counts {
  uint32_t values = 0, missed = 0, nodes = 0, nodesMissed = 0;
};

class Vault {
 public:
  // Both point into the file as the game read it.
  bool Read(const uint8_t* bin, uint32_t binSize, const uint8_t* vlt, uint32_t vltSize) {
    bin_.assign(bin, bin + binSize);
    vlt_.assign(vlt, vlt + vltSize);
    uint32_t expAt = 0, ptrAt = 0, ptrSize = 0;
    for (uint32_t o = 0; o + 8 <= vltSize;) {
      uint32_t tag = Be32(vlt + o), size = Be32(vlt + o + 4);
      if (size < 8 || size > vltSize - o) break;
      if (tag == 'DatN') datAt_ = o;
      if (tag == 'ExpN') expAt = o;
      if (tag == 'PtrN') ptrAt = o, ptrSize = size;
      o += size;
    }
    if (!datAt_ || !expAt || !ptrAt) return false;
    uint32_t section = 0;
    std::unordered_map<uint32_t, uint32_t> fromVlt;
    for (uint32_t o = ptrAt + 8; o + 12 <= ptrAt + ptrSize; o += 12) {
      uint32_t at = Be32(vlt + o), type = Be16(vlt + o + 4), index = Be16(vlt + o + 6), to = Be32(vlt + o + 8);
      if (type == 0) break;
      if (type == 2) {
        section = index;
      } else if (type == 3 && section == 1) {
        binPointers_.push_back({at, to, uint16_t(index)});
      } else if (type == 3 && section == 0 && index == 1) {
        fromVlt[at] = to;
      } else {
        return false;  // (no database has any other kind)
      }
    }
    for (uint32_t i = 0; i < binPointers_.size(); i++) binPointerAt_[binPointers_[i].at] = i;
    uint32_t count = Be32(vlt + expAt + 8);
    records_.reserve(count + 512);
    for (uint32_t i = 0; i < count; i++) {
      const uint8_t* e = vlt + expAt + 12 + i * 16;
      auto r = std::make_unique<Record>();
      r->id = Be32(e), r->type = Be32(e + 4), r->size = Be32(e + 8), r->at = Be32(e + 12);
      if (r->at + uint64_t(r->size) > vltSize) return false;
      const uint8_t* p = vlt + r->at;
      if (r->type == kCollectionLoad) {
        r->collection = true;
        r->key = Be32(p), r->cls = Be32(p + 4), r->parent = Be32(p + 8);
        r->shift = Be32(p + 16);
        uint32_t entries = Be32(p + 20), types = Be16(p + 24), typesRoom = Be16(p + 26);
        if (32 + typesRoom * 4ull + entries * 12ull > r->size) return false;
        for (uint32_t t = 0; t < types; t++) r->types.push_back(Be32(p + 32 + t * 4));
        auto to = fromVlt.find(r->at + 28);
        if (to != fromVlt.end()) r->layout = to->second, refs_[to->second]++;
        for (uint32_t n = 0; n < entries; n++) {
          uint32_t o = 32 + typesRoom * 4 + n * 12;
          const uint8_t* q = p + o;
          uint32_t type = Be16(q + 8);
          if (type >= types) return false;
          Entry en{Be32(q), Be32(q + 4), r->types[type], q[10], q[11]};
          auto f = fromVlt.find(r->at + o + 4);
          if (f != fromVlt.end()) en.to = f->second, refs_[f->second]++;
          r->entries.push_back(en);
        }
        byKey_[Key(r->cls, r->key)] = r.get();
      } else {
        for (uint32_t o = 0; o + 4 <= r->size; o += 4) {
          auto f = fromVlt.find(r->at + o);
          if (f != fromVlt.end()) otherPointers_.push_back({r.get(), {o, f->second, 1}});
        }
        if (r->type == kClassLoad) classes_[Be32(p)] = r.get();
      }
      records_.push_back(std::move(r));
    }
    return true;
  }

  void Apply(const mods::Table& t, Counts& c) {
    uint32_t cls = 0;
    Record* node = nullptr;
    bool had = false;
    for (uint32_t i = 0; i < t.count;) {
      const uint32_t* w = t.words + i;
      switch (w[0] >> 24) {
        case mods::kNode:
          cls = w[1], node = Find(w[1], w[2]);
          had = node != nullptr;
          i += 3;
          break;
        case mods::kSet: {
          uint32_t count = w[2] & 0xFFFF, first = w[2] >> 16;
          for (uint32_t n = 0; n < count; n++) {
            bool ok = node && Set(*node, w[1], first + n, w[0] & 0xFFFF, w[0] >> 16 & 0xFF, w[3 + n]);
            if (ok) c.values++;
            else if (had) c.missed++;
          }
          i += 3 + count;
          break;
        }
        case mods::kCopy: Tell(c, Copy(w[1], w[2], w[3], w[4], w[5]), Has(w[1])); i += 6; break;
        case mods::kRename: Tell(c, Rename(w[1], w[2], w[3], w[4]), Has(w[1])); i += 5; break;
        case mods::kDelete: Tell(c, Delete(w[1], w[2]), Has(w[1])); i += 3; break;
        case mods::kResize: if (node) Tell(c, Resize(*node, w[1], w[2]), true); i += 3; break;
        case mods::kAdd: if (node) Tell(c, Add(*node, w[1], w[2]), true); i += 3; break;
        case mods::kSetPart: {
          Record* r = Find(w[1], w[2]);
          if (r) Tell(c, SetPart(*r, w[3], w[4], w[5]), true);
          i += 6;
          break;
        }
        default: PS_LOG("mods", "bad table"); return;
      }
    }
    (void)cls;
  }

  // References still to a record's old name, with nothing there any more, go to
  // its new one: Sharp Driving renames the cars' drag setups and leaves out the
  // DBR9's first one and other mods' copies of the cars.
  uint32_t FollowRenames() {
    uint32_t n = 0;
    if (renamed_.empty()) return 0;
    for (auto& r : records_) {
      const ClassDef* c = r->collection && !r->gone ? FindClass(r->cls) : nullptr;
      for (uint32_t i = 0; c && i < c->count; i++) {
        const FieldDef& f = mods::kFieldDefs[c->first + i];
        if (f.type != kRefSpec) continue;
        uint32_t at = kNone;
        if (f.flags & mods::kInLayout) {
          if (r->layout != kNone) at = r->layout + f.offset;
        } else {
          for (const Entry& e : r->entries)
            if (e.field == f.field) at = e.to;
        }
        if (at == kNone) continue;
        uint32_t count = 1;
        if (f.flags & mods::kArray) count = Be16(&bin_[at + 2]), at += 8;
        for (uint32_t k = 0; k < count; k++) {
          uint32_t cls = Be32(&bin_[at + k * 12]), key = Be32(&bin_[at + k * 12 + 4]);
          auto to = renamed_.find(Key(cls, key));
          if (to == renamed_.end() || Find(cls, key) || !Find(cls, to->second)) continue;
          // (Set may move the data; the next round reads the same values from the old place)
          if (Set(*r, f.field, k, 4, 4, to->second)) n++;
        }
      }
    }
    return n;
  }

  bool changed() const { return changed_; }        // any value
  bool restructured() const { return restructured_; }  // records or sizes: needs Build
  const std::vector<uint8_t>& bin() const { return bin_; }
  const std::vector<uint8_t>& vlt() const { return vlt_; }

  // Makes vlt again from the records.
  void Build() {
    std::vector<uint8_t> out(vlt_.begin(), vlt_.begin() + datAt_);
    std::vector<Pointer> pointers;
    auto chunk = [&](uint32_t tag) {
      uint32_t at = uint32_t(out.size());
      Add32(out, tag), Add32(out, 0);
      return at;
    };
    auto close = [&](uint32_t at) {
      out.resize(AlignUp(uint32_t(out.size()), 16));
      Put32(&out[at + 4], uint32_t(out.size()) - at);
    };
    uint32_t dat = chunk('DatN');
    std::unordered_map<const Record*, uint32_t> newAt;
    for (auto& rp : records_) {
      Record& r = *rp;
      if (r.gone) continue;
      out.resize(AlignUp(uint32_t(out.size()), 8));
      uint32_t at = uint32_t(out.size());
      newAt[&r] = at;
      if (!r.collection) {
        out.insert(out.end(), vlt_.begin() + r.at, vlt_.begin() + r.at + r.size);
        continue;
      }
      Add32(out, r.key), Add32(out, r.cls), Add32(out, r.parent);
      uint32_t n = uint32_t(r.entries.size()), types = uint32_t(r.types.size()), room = (types + 1) & ~1u;
      Add32(out, n), Add32(out, r.shift), Add32(out, n);
      Add32(out, types << 16 | room);
      if (r.layout != kNone) pointers.push_back({at + 28, r.layout, 1});
      Add32(out, 0);
      for (uint32_t t : r.types) Add32(out, t);
      if (room != types) Add32(out, 0);
      for (const Entry& e : r.entries) {
        Add32(out, e.field);
        if (e.to != kNone) pointers.push_back({uint32_t(out.size()), e.to, 1});
        Add32(out, e.to != kNone ? 0 : e.value);
        uint32_t type = uint32_t(std::find(r.types.begin(), r.types.end(), e.type) - r.types.begin());
        Add32(out, type << 16 | e.flags << 8 | e.more);
      }
      r.size = uint32_t(out.size()) - at;
    }
    for (auto& [r, p] : otherPointers_) pointers.push_back({newAt[r] + p.at, p.to, 1});
    close(dat);
    uint32_t exp = chunk('ExpN');
    uint32_t countAt = uint32_t(out.size()), count = 0;
    Add32(out, 0);
    for (auto& r : records_) {
      if (r->gone) continue;
      Add32(out, r->id), Add32(out, r->type), Add32(out, r->size), Add32(out, newAt[r.get()]);
      count++;
    }
    Put32(&out[countAt], count);
    close(exp);
    uint32_t ptr = chunk('PtrN');
    auto add = [&](uint32_t at, uint32_t type, uint32_t index, uint32_t to) {
      Add32(out, at), Add32(out, type << 16 | index), Add32(out, to);
    };
    add(0, 2, 1, 0);
    for (const Pointer& p : binPointers_) add(p.at, 3, p.section, p.to);
    add(0, 2, 0, 0);
    for (const Pointer& p : pointers) add(p.at, 3, p.section, p.to);
    add(0, 0, 0, 0);
    close(ptr);
    vlt_ = std::move(out);
  }

 private:
  static uint64_t Key(uint32_t cls, uint32_t key) { return uint64_t(cls) << 32 | key; }
  static void Tell(Counts& c, bool ok, bool here) {
    if (ok) c.nodes++;
    else if (here) c.nodesMissed++;
  }
  bool Has(uint32_t cls) const { return classes_.count(cls) != 0; }
  Record* Find(uint32_t cls, uint32_t key) {
    auto f = byKey_.find(Key(cls, key));
    return f == byKey_.end() ? nullptr : f->second;
  }

  // A copy of `size` bytes of bin at the end of it, with its pointers; as aligned as the original.
  uint32_t Clone(uint32_t from, uint32_t size, uint32_t room = 0) {
    room = std::max(room, size);
    uint32_t at = AlignUp(uint32_t(bin_.size()), 16) + (from & 15);
    bin_.resize(at + room);
    uint32_t have = std::min(size, at - from);
    memcpy(&bin_[at], &bin_[from], have);
    for (uint32_t o = 0; o + 4 <= size; o += 4) {
      auto p = binPointerAt_.find(from + o);
      if (p == binPointerAt_.end()) continue;
      binPointerAt_[at + o] = uint32_t(binPointers_.size());
      Pointer copy = binPointers_[p->second];
      copy.at = at + o;
      binPointers_.push_back(copy);
    }
    restructured_ = true;
    return at;
  }
  // Records share data until it is written.
  void Own(uint32_t& to, uint32_t size) {
    uint32_t& n = refs_[to];
    if (n <= 1) return;
    n--;
    to = Clone(to, size);
    refs_[to] = 1;
  }
  uint32_t DataSize(uint32_t at, const FieldDef& f) const {
    return f.flags & mods::kArray ? 8 + uint32_t(Be16(&bin_[at])) * Be16(&bin_[at + 4]) : f.size;
  }

  // Where a field's data is in bin (kNone if it is in the entry itself, or not there).
  uint32_t Locate(Record& r, const FieldDef& f, Entry** entry) {
    *entry = nullptr;
    if (f.flags & mods::kInLayout) {
      if (r.layout == kNone) return kNone;
      Own(r.layout, LayoutSize(r.cls));
      return r.layout + f.offset;
    }
    for (Entry& e : r.entries) {
      if (e.field != f.field) continue;
      *entry = &e;
      if (e.to == kNone) return kNone;
      Own(e.to, DataSize(e.to, f));
      return e.to;
    }
    return kNone;
  }

  bool Set(Record& r, uint32_t field, uint32_t index, uint32_t offset, uint32_t size, uint32_t value) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f) return false;
    Entry* e;
    uint32_t at = Locate(r, *f, &e);
    if (at == kNone) {
      if (!e || !(e->flags & kInline) || index || offset) return false;
      e->value = size == 1   ? value << 24 | (e->value & 0xFFFFFF)
                 : size == 2 ? value << 16 | (e->value & 0xFFFF)
                             : value;
      // Keeps vlt_ right too, for the files that are changed in place.
      if (r.size && !r.changed) {
        uint32_t i = uint32_t(e - r.entries.data());
        Put32(&vlt_[r.at + 32 + ((r.types.size() + 1) & ~size_t(1)) * 4 + i * 12 + 4], e->value);
      }
      changed_ = true;
      return true;
    }
    if (f->flags & mods::kArray) {
      if (index >= Be16(&bin_[at + 2])) return false;
      at += 8 + index * Be16(&bin_[at + 4]);
    } else if (index) {
      return false;
    }
    if (at + offset + size > bin_.size()) return false;
    if (size == 1) bin_[at + offset] = uint8_t(value);
    else if (size == 2) Put16(&bin_[at + offset], value);
    else Put32(&bin_[at + offset], value);
    changed_ = true;
    return true;
  }

  bool Resize(Record& r, uint32_t field, uint32_t count) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f || !(f->flags & mods::kArray) || count > f->max) return false;
    Entry* e;
    uint32_t at = Locate(r, *f, &e);
    if (at == kNone) return false;
    uint32_t room = Be16(&bin_[at]), had = Be16(&bin_[at + 2]);
    if (count > room) {
      if (!e) return false;
      refs_[e->to] = 0;
      e->to = at = Clone(at, 8 + had * f->size, 8 + count * f->size);
      refs_[at] = 1;
      Put16(&bin_[at], count);
    } else if (count > had) {
      memset(&bin_[at + 8 + had * f->size], 0, (count - had) * f->size);
    }
    Put16(&bin_[at + 2], count);
    changed_ = true;
    return true;
  }

  bool Add(Record& r, uint32_t field, uint32_t count) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f || f->flags & mods::kInLayout) return false;
    for (const Entry& e : r.entries)
      if (e.field == field) return false;
    bool array = f->flags & mods::kArray;
    if (!array && f->size <= 4) {
      r.entries.push_back({field, 0, f->type, kInline, 0});
    } else {
      uint32_t at = AlignUp(uint32_t(bin_.size()), 16) + (array ? 8 : 0);  // (elements on 16)
      bin_.resize(at + (array ? 8 + count * f->size : f->size));
      if (array) Put16(&bin_[at], count), Put16(&bin_[at + 2], count), Put16(&bin_[at + 4], f->size);
      refs_[at] = 1;
      r.entries.push_back({field, 0, f->type, array ? kEntryArray : uint8_t(0), 0, at});
    }
    r.shift = 0;  // (the game's own value only spreads the fields it was made for)
    if (std::find(r.types.begin(), r.types.end(), f->type) == r.types.end()) r.types.push_back(f->type);
    Touch(r);
    return true;
  }

  bool Copy(uint32_t cls, uint32_t from, uint32_t parent, uint32_t key, uint32_t id) {
    Record* s = Find(cls, from);
    if (!s || Find(cls, key) || !Find(cls, parent)) return false;
    auto r = std::make_unique<Record>(*s);
    r->id = id, r->key = key, r->parent = parent;
    r->at = r->size = 0;
    if (r->layout != kNone) refs_[r->layout]++;
    for (Entry& e : r->entries)
      if (e.to != kNone) refs_[e.to]++;
    Touch(*r);
    byKey_[Key(cls, key)] = r.get();
    records_.push_back(std::move(r));
    Count(cls, 1);
    return true;
  }

  bool Rename(uint32_t cls, uint32_t from, uint32_t key, uint32_t id) {
    Record* r = Find(cls, from);
    if (!r || Find(cls, key)) return false;
    byKey_.erase(Key(cls, from));
    renamed_[Key(cls, from)] = key;
    r->key = key, r->id = id;
    byKey_[Key(cls, key)] = r;
    Touch(*r);
    for (auto& c : records_)
      if (c->collection && !c->gone && c->cls == cls && c->parent == from) c->parent = key;
    return true;
  }

  bool Delete(uint32_t cls, uint32_t key) {
    Record* r = Find(cls, key);
    if (!r) return false;
    // Its children go too, as in VltEd (Noob's overhaul counts on it for the S2000).
    for (auto& c : records_)
      if (c->collection && !c->gone && c->cls == cls && c->parent == key && c.get() != r) Delete(cls, c->key);
    r->gone = true;
    if (r->layout != kNone) refs_[r->layout]--;
    for (Entry& e : r->entries)
      if (e.to != kNone) refs_[e.to]--;
    byKey_.erase(Key(cls, key));
    restructured_ = changed_ = true;
    Count(cls, -1);
    return true;
  }

  // A part of a car's part list: a pointer to 12-byte references, class and key first.
  bool SetPart(Record& r, uint32_t field, uint32_t index, uint32_t value) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f || f->size != 12) return false;
    Entry* e;
    uint32_t at = Locate(r, *f, &e);
    if (at == kNone || index >= Be32(&bin_[at + 4])) return false;
    auto p = binPointerAt_.find(at);
    if (p == binPointerAt_.end()) return false;
    uint32_t to = binPointers_[p->second].to + index * 12 + 4;
    if (to + 4 > bin_.size()) return false;
    Put32(&bin_[to], value);
    changed_ = true;
    return true;
  }

  void Touch(Record& r) { r.changed = true, restructured_ = changed_ = true; }
  // The class keeps how many records it has.
  void Count(uint32_t cls, int d) {
    auto c = classes_.find(cls);
    if (c == classes_.end()) return;
    uint8_t* n = &vlt_[c->second->at + 4];
    Put32(n, Be32(n) + d);
  }

  std::vector<uint8_t> bin_, vlt_;
  uint32_t datAt_ = 0;
  std::vector<std::unique_ptr<Record>> records_;
  std::unordered_map<uint64_t, Record*> byKey_;
  std::unordered_map<uint64_t, uint32_t> renamed_;
  std::unordered_map<uint32_t, Record*> classes_;
  std::vector<Pointer> binPointers_;
  std::unordered_map<uint32_t, uint32_t> binPointerAt_;  // place -> index
  std::vector<std::pair<Record*, Pointer>> otherPointers_;  // of the other records; `at` within the record
  std::unordered_map<uint32_t, uint32_t> refs_;  // data in bin -> records that use it
  bool changed_ = false, restructured_ = false;
};

// ---- the player's choice ----

struct Mod {
  const char* name;
  const mods::Table* table;
};
std::vector<Mod> g_mods;  // in the order they are applied

// What a car costs: what the game says (nothing if an installed pack has it), its
// price, or nothing.
enum class Cost : uint8_t { Game, Cash, Free };
enum Kind { kOrdinary, kBooster, kCollector };  // (Multi Unlocker's 16 and 5 cars, and all others)
Cost g_cost[3] = {};
enum class Tier : uint8_t { Game, Career, Start } g_boosterTier = Tier::Game;
bool g_anyCost = false;  // one of g_cost isn't Game

struct FileVault {  // an entry of the file's header, which is little-endian until the game swaps it
  uint32_t binSize, vltSize, bin, vlt;
};
FileVault ReadEntry(const uint8_t* file, uint32_t i) {
  const uint8_t* e = file + 16 + i * 20;
  return {Le32(e + 4), Le32(e + 8), Le32(e + 12), Le32(e + 16)};
}

void Report(const char* file, const std::vector<Counts>& counts) {
  for (size_t i = 0; i < g_mods.size(); i++) {
    const Counts& c = counts[i];
    if (c.values || c.missed || c.nodes || c.nodesMissed)
      PS_LOG("mods", "%s: %s: %u values (%u not there), %u records (%u not there)", file, g_mods[i].name, c.values,
             c.missed, c.nodes, c.nodesMissed);
  }
}

// PS_MODS_DUMP=<folder>: the databases as changed, for tests.
void Dump(const char* name, const uint8_t* p, size_t size) {
  static const char* dir = getenv("PS_MODS_DUMP");
  if (!dir) return;
  if (FILE* f = fopen((std::string(dir) + "/" + name + ".BIN").c_str(), "wb")) {
    fwrite(p, 1, size, f);
    fclose(f);
  }
}

// A database file of one vault, with the mods; empty if nothing changes.
std::vector<uint8_t> Rebuild(const uint8_t* file, uint32_t index, const char* name) {
  FileVault v = ReadEntry(file, index);
  Vault vault;
  if (!vault.Read(file + v.bin, v.binSize, file + v.vlt, v.vltSize)) {
    PS_LOG("mods", "%s: not read; left as it is", name);
    return {};
  }
  std::vector<Counts> counts(g_mods.size());
  for (size_t i = 0; i < g_mods.size(); i++) vault.Apply(*g_mods[i].table, counts[i]);
  Report(name, counts);
  if (uint32_t n = vault.FollowRenames()) PS_LOG("mods", "%s: %u references follow a renamed record", name, n);
  if (!vault.changed()) return {};
  if (vault.restructured()) vault.Build();
  std::vector<uint8_t> out(file, file + v.bin);
  out.insert(out.end(), vault.bin().begin(), vault.bin().end());
  uint32_t vlt = AlignUp(uint32_t(out.size()), 128);
  out.resize(vlt);
  out.insert(out.end(), vault.vlt().begin(), vault.vlt().end());
  out.resize(AlignUp(uint32_t(out.size()), 128));
  uint8_t* e = &out[16 + index * 20];
  PutLe32(e + 4, uint32_t(vault.bin().size())), PutLe32(e + 8, uint32_t(vault.vlt().size())), PutLe32(e + 16, vlt);
  PS_LOG("mods", "%s: data %u -> %zu KiB, records %u -> %zu KiB", name, v.binSize >> 10, vault.bin().size() >> 10,
         v.vltSize >> 10, vault.vlt().size() >> 10);
  Dump(name, out.data(), out.size());
  return out;
}

}  // namespace

void rt::SetMods(const ModChoice& c) {
  g_mods.clear();
  auto add = [](bool on, const char* name, const mods::Table& t) {
    if (on) g_mods.push_back({name, &t});
  };
  // Kings' cars are copies of the game's own, so before a handling mod changes those.
  // It also sets some of what Noob's AI and drift difficulties do: Normal leaves the
  // Kings' values, a harder one replaces them.
  if (c.hardcoreKings) {
    add(true, "Hardcore Kings", mods::kHardcoreKings);
    add(c.kingsReduced, "Kings: Reduced Difficulty", mods::kKingsReduced);
  }
  if (c.handling == Handling::NoobsOverhaul) {
    const auto& n = c.noob;
    add(true, "Noob's Handling Overhaul", mods::kNoobHandling);
    add(n.fastShift, "Noob's: 2x Faster Shifting", mods::kNoobFastShift);
    add(n.noTopSpeed, "Noob's: Top Speed Limit Removed", mods::kNoobNoTopSpeed);
    add(n.ai == Level::Hard, "Noob's: AI Hard", mods::kNoobAiHard);
    add(n.ai == Level::Extreme, "Noob's: AI Extreme", mods::kNoobAiExtreme);
    add(n.drift == Level::Hard, "Noob's: Drift Hard", mods::kNoobDriftHard);
    add(n.drift == Level::Extreme, "Noob's: Drift Extreme", mods::kNoobDriftExtreme);
    add(n.driftAllCars, "Noob's: Drift for FWD and AWD", mods::kNoobDriftAllCars);
    add(n.driftEqual, "Noob's: Equal Drift Multipliers", mods::kNoobDriftEqual);
    add(n.nitrous, "Noob's: Nitrous for Veyron and DBR9", mods::kNoobNitrous);
    add(n.mcLarenSound, "Noob's: McLaren F1 Sound Fix", mods::kNoobMcLarenSound);
    add(n.fastSteering, "Noob's: Speed Challenge Steering Fast", mods::kNoobSteeringFast);
    add(n.gameGrip, "Noob's: Surface Grip 1.0", mods::kNoobGripGame);
    add(n.hardcoreDamage, "Noob's: Hardcore Damage", mods::kNoobDamageHardcore);
  }
  if (c.handling == Handling::SharpDriving) {
    add(true, "Sharp Driving", mods::kSharpDriving);
    add(c.sharpNoAssists, "Sharp Driving: Remove Assists", mods::kSharpNoAssists);
  }
  add(c.steeringFix, "Steering Input Fix", mods::kSteeringFix);
  add(c.hoodCam, "Centered Hood Cam", mods::kHoodCam);
  if (c.economy != Economy::Game) {
    add(c.economy == Economy::Ryo, "Economy Overhaul (Ryo)", mods::kEconomyRyo);
    add(c.economy == Economy::Grinder, "Economy Overhaul (Grinder)", mods::kEconomyGrinder);
    add(c.economy == Economy::Sponsor, "Economy Overhaul (Sponsor)", mods::kEconomySponsor);
    add(c.economy == Economy::Sheik, "Economy Overhaul (Sheik)", mods::kEconomySheik);
    add(c.repairCosts, "Economy: Cost Script", mods::kEconomyRepairCosts);
    add(c.repairMarkers == RepairMarkers::More, "Economy: Repair Markers Increased", mods::kEconomyMoreMarkers);
    add(c.repairMarkers == RepairMarkers::Fewer, "Economy: Repair Markers Decreased", mods::kEconomyFewerMarkers);
  }
  const auto& u = c.unlocker;
  const bool unlocker = c.multiUnlocker, booster = unlocker && u.boosterCars;
  add(booster, "Multi Unlocker: Booster Pack Cars", mods::kBoosterCars);
  add(booster && !u.boosterFromStart, "Multi Unlocker: Booster Pack Tiers", mods::kBoosterTiers);
  add(unlocker && u.collectorCars, "Multi Unlocker: Collector's Edition Cars", mods::kCollectorCars);
  add(unlocker && u.collectorDays, "Multi Unlocker: Collector's Edition Race Days", mods::kCollectorDays);
  const Cost others = c.economy != Economy::Game ? Cost::Cash : Cost::Game;
  g_cost[kOrdinary] = booster && !u.boosterFree ? Cost::Cash : others;
  g_cost[kBooster] = !booster ? others : u.boosterFree ? Cost::Free : Cost::Cash;
  g_cost[kCollector] = unlocker && u.collectorCars ? Cost::Cash : others;
  g_anyCost = false;
  for (Cost cost : g_cost) g_anyCost |= cost != Cost::Game;
  g_boosterTier = !booster ? Tier::Game : u.boosterFromStart ? Tier::Start : Tier::Career;
  std::string on;
  for (const Mod& m : g_mods) on += std::string(on.empty() ? "" : ", ") + m.name;
  if (g_cost[kBooster] == Cost::Free) on += ", Multi Unlocker: Booster Pack Cars Free";
  PS_LOG("mods", "on: %s", on.empty() ? "none" : on.c_str());
}

// Registers a database the game has read: r3 the file, r4 the vault's name, r5
// where the copy's address goes, r6, r7 whether to copy bin (the caller frees the
// file) or to use it where it is.
PPC_FUNC_IMPL(__imp__sub_825D72B8);
PPC_FUNC(sub_825D72B8) {
  uint32_t file = ctx.r3.u32;
  if (g_mods.empty() || memcmp(rt::Host(file), "VPAK", 4)) return __imp__sub_825D72B8(ctx, base);
  const char* name = reinterpret_cast<const char*>(rt::Host(ctx.r4.u32));
  const uint8_t* p = rt::Host(file);
  uint32_t index = kNone;
  for (uint32_t i = 0, n = Le32(p + 4); i < n && index == kNone; i++)
    if (!strcmp(reinterpret_cast<const char*>(p + Le32(p + 8) + Le32(p + 16 + i * 20)), name)) index = i;
  std::vector<uint8_t> out;
  if (index != kNone) out = Rebuild(p, index, name);
  uint32_t mine = out.empty() ? 0 : rt::Alloc(rt::Region::Virtual, uint32_t(out.size()));
  if (!mine) {
    if (!out.empty()) PS_LOG("mods", "%s: no memory; left as it is", name);
    return __imp__sub_825D72B8(ctx, base);
  }
  memcpy(rt::Host(mine), out.data(), out.size());
  bool copied = ctx.r7.u8 != 0;
  ctx.r3.u64 = mine;
  __imp__sub_825D72B8(ctx, base);
  if (copied) rt::Free(mine);
}

// GAMEPLAY.BIN has hundreds of small vaults, and the mods only set values that
// are there, so it is changed where the game has it. This swaps the header of the
// file just read (r3): called for it and for the databases above, which have had
// theirs by then.
PPC_FUNC_IMPL(__imp__sub_825180E0);
PPC_FUNC(sub_825180E0) {
  uint8_t* file = rt::Host(ctx.r3.u32);
  uint32_t n = g_mods.empty() || memcmp(file, "VPAK", 4) ? 0 : Le32(file + 4);
  if (n > 1 && n < 0x10000) {
    std::vector<Counts> counts(g_mods.size());
    uint32_t changed = 0;
    for (uint32_t i = 0; i < n; i++) {
      FileVault v = ReadEntry(file, i);
      Vault vault;
      if (!vault.Read(file + v.bin, v.binSize, file + v.vlt, v.vltSize)) continue;
      for (size_t m = 0; m < g_mods.size(); m++) vault.Apply(*g_mods[m].table, counts[m]);
      if (!vault.changed()) continue;
      if (vault.restructured()) {
        PS_LOG("mods", "gameplay: vault %u would change size; left as it is", i);
        continue;
      }
      memcpy(file + v.bin, vault.bin().data(), v.binSize);
      memcpy(file + v.vlt, vault.vlt().data(), v.vltSize);
      changed++;
    }
    Report("gameplay", counts);
    PS_LOG("mods", "gameplay: %u of %u vaults changed", changed, n);
    FileVault last = ReadEntry(file, n - 1);
    Dump("gameplay", file, last.vlt + last.vltSize);
  }
  __imp__sub_825180E0(ctx, base);
}

// ---- The price and the tier of an installed pack's cars ----
// The game gives them away: the price is 0, and what was saved isn't in the car's
// worth. Both come from "an installed pack has this car" (sub_823670A0), which also
// means the car can be had at all and needs no tier. Only the cost changes here, and
// for the Booster Pack cars the tier.
PPC_EXTERN_FUNC(sub_82366890);
PPC_EXTERN_FUNC(sub_823B8AD0);
thread_local bool t_cost = false;  // in one of the routines below that work out or take a cost
thread_local bool t_tier = false;  // finding out if a car's tier is reached

// The hash the Car Lot knows a car (its record) by.
static uint32_t CarType(PPCContext& ctx, uint8_t* base, uint32_t car) {
  PPCContext call = ctx;
  call.r1.u64 = ctx.r1.u32 - 0x80;
  call.r3.u64 = car;
  sub_82366890(call, base);
  return call.r3.u32;
}
static Kind KindOf(uint32_t type) {
  static const uint32_t kBoosters[] = {0x3ACE7602, 0x949D39B4, 0x6123B6F6, 0xF2057387, 0xDC9D5EDA, 0xF8D805B3,
                                       0xBE67BEF5, 0x3AFA3CB9, 0x92230006, 0x70050D8F, 0x456375C6, 0x22AD5D36,
                                       0x8487FB03, 0x40ED0B84, 0x1E264CDF, 0xA09BD7CA};
  static const uint32_t kCollectors[] = {0x031CCE39, 0xF73D5969, 0x493808B0, 0x8C1232D9, 0x4AF1D2B7};
  if (std::find(std::begin(kBoosters), std::end(kBoosters), type) != std::end(kBoosters)) return kBooster;
  if (std::find(std::begin(kCollectors), std::end(kCollectors), type) != std::end(kCollectors)) return kCollector;
  return kOrdinary;
}

bool rt::PackCarCostsCash(PPCContext& ctx, uint8_t* base, uint32_t car) {
  return g_anyCost && g_cost[KindOf(CarType(ctx, base, car))] == Cost::Cash;
}

PPC_FUNC_IMPL(__imp__sub_823670A0);
PPC_FUNC(sub_823670A0) {
  if (t_tier) {
    ctx.r3.u64 = 0;
    return;
  }
  if (t_cost) {
    const Cost cost = g_cost[KindOf(CarType(ctx, base, ctx.r3.u32))];
    if (cost != Cost::Game) {
      ctx.r3.u64 = cost == Cost::Free;
      return;
    }
  }
  __imp__sub_823670A0(ctx, base);
}

static void WithCost(PPCContext& ctx, uint8_t* base, PPCFunc* game) {
  t_cost = g_anyCost;
  game(ctx, base);
  t_cost = false;
}
PPC_FUNC_IMPL(__imp__sub_823A6D20);  // what a new car costs, with its parts
PPC_FUNC(sub_823A6D20) { WithCost(ctx, base, __imp__sub_823A6D20); }
PPC_FUNC_IMPL(__imp__sub_823A7458);  // what a car with its parts is worth
PPC_FUNC(sub_823A7458) { WithCost(ctx, base, __imp__sub_823A7458); }
PPC_FUNC_IMPL(__imp__sub_823A8910);  // a car is bought: +0x10 bit 5, "it was free", for its sale
PPC_FUNC(sub_823A8910) { WithCost(ctx, base, __imp__sub_823A8910); }

// Is a car (r3) free? With a price, of the game's reasons only a secret code's stays:
// code 16 and the car it gives.
PPC_FUNC_IMPL(__imp__sub_82366D28);
PPC_FUNC(sub_82366D28) {
  if (!g_anyCost) return __imp__sub_82366D28(ctx, base);
  const uint32_t type = CarType(ctx, base, ctx.r3.u32);
  const Cost cost = g_cost[KindOf(type)];
  if (cost == Cost::Game) return __imp__sub_82366D28(ctx, base);
  bool free = cost == Cost::Free;
  if (type == 0x66479D2F) {
    PPCContext call = ctx;
    call.r1.u64 = ctx.r1.u32 - 0x80;
    call.r3.u64 = 0x83091964, call.r4.u64 = 16;
    sub_823B8AD0(call, base);
    free = call.r3.u8 != 0;
  }
  ctx.r3.u64 = free;
}

// (The Car Lot's car is a global's, not an argument; sub_82367220 reads it there too.)
void rt::CarTierReached(PPCContext& ctx, uint8_t* base, PPCFunc* game) {
  const uint32_t car = g_boosterTier == Tier::Game ? 0 : rt::Ld32(0x830A88CC);
  if (!car || KindOf(CarType(ctx, base, car)) != kBooster) return game(ctx, base);
  if (g_boosterTier == Tier::Start) {
    ctx.r3.u64 = 1;
    return;
  }
  t_tier = true;
  game(ctx, base);
  t_tier = false;
}

// The Car Lot when the packs change: it sets an installed pack's car to 0 and opens
// its purchase. With a cost it only shows the car again.
PPC_EXTERN_FUNC(sub_827825D0);
PPC_FUNC_IMPL(__imp__sub_82783770);
PPC_FUNC(sub_82783770) {
  const uint32_t lot = ctx.r3.u32, cars = rt::Ld32(0x82BC484C);
  if (g_anyCost && cars && rt::Ld32(lot + 4) != 8) {
    const uint32_t id = rt::Ld32(rt::Ld32(lot + 260) + rt::Ld32(lot + 280) * 32 + 20);
    for (uint32_t i = 0, car = cars + 576; i < 410; i++, car += 24)
      if (rt::Ld32(car) == id) {
        if (rt::PackCarCostsCash(ctx, base, car)) return sub_827825D0(ctx, base);
        break;
      }
  }
  __imp__sub_82783770(ctx, base);
}

#ifndef __APPLE__
// Desktop tests: PS_MODS="noob,sharp,steer,hood,ryo,grinder,sponsor,sheik,kings,unlock"
// and the options, as below.
static const bool g_fromEnvironment = [] {
  const char* e = getenv("PS_MODS");
  if (!e) return false;
  auto has = [s = "," + std::string(e) + ","](const char* n) { return s.find("," + std::string(n) + ",") != s.npos; };
  rt::ModChoice c;
  c.handling = has("noob") ? rt::Handling::NoobsOverhaul : has("sharp") ? rt::Handling::SharpDriving : rt::Handling::Game;
  c.economy = has("ryo") ? rt::Economy::Ryo : has("grinder") ? rt::Economy::Grinder : has("sponsor") ? rt::Economy::Sponsor
              : has("sheik") ? rt::Economy::Sheik : rt::Economy::Game;
  c.multiUnlocker = has("unlock");
  auto level = [&](const char* hard, const char* extreme) {
    return has(extreme) ? rt::Level::Extreme : has(hard) ? rt::Level::Hard : rt::Level::Normal;
  };
  c.noob = {has("noob-steer"), level("noob-aihard", "noob-aiextreme"), level("noob-drifthard", "noob-driftextreme"),
            has("noob-grip"), has("noob-damage"), has("noob-topspeed"), has("noob-shift"), has("noob-driftall"),
            has("noob-driftequal"), has("noob-nos"), has("noob-mclaren")};
  c.sharpNoAssists = has("sharp-noassists"), c.kingsReduced = has("kings-reduced"), c.repairCosts = has("eco-costs");
  c.repairMarkers = has("eco-more") ? rt::RepairMarkers::More : has("eco-fewer") ? rt::RepairMarkers::Fewer
                                                                               : rt::RepairMarkers::Game;
  c.unlocker = {!has("unlock-nobooster"), has("unlock-free"), has("unlock-start"), !has("unlock-nocollector"),
                !has("unlock-nodays")};
  c.steeringFix = has("steer"), c.hoodCam = has("hood"), c.hardcoreKings = has("kings");
  rt::SetMods(c);
  return true;
}();
#endif
