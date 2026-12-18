#!/usr/bin/env python3
"""Builds the HD UI and HD Liveries mods' texture packs, out/mods/hdui.pak and
hdliveries.pak (read by src/runtime/hd_textures.cpp, put in the app by build_ipa.py).

  python tools/gen_textures.py [--toolchains <toolchain.yml>] [--force]

Needs Pillow. What it reads:

  the mods folder of toolchain.yml
      HD UI (nfsmods.xyz 3651): its zip, or any archive or folder with its assets/ folder
      HD Liveries (nfsmods.xyz 4498): the archive its download link gives (a .zip, .rar or
      .7z, opened with 7-Zip), or a folder, with the 2048/ set of .dds files
  game.iso of toolchain.yml
      the 360's own fonts (GLOBALA.BUN, GLOBALB.LZC), whose letters the HD fonts are fitted to
  tools/hd_textures.json
      the 360's textures that the mods replace: names, packs and sizes

The mods are unpacked to out/private/hd. Nothing is done when the packs are newer than
all of these (out/mods/hd.stamp), unless --force.

Pack (little-endian): "PSTX", version, entries, 0; per entry (40 bytes) the texture's
name hash, its pack's name hash (0: any), width, height, the original's width, height,
format (20 DXT5, 59 alpha only: white with the block's value as alpha), levels,
offset, stored size, unpacked size, 0. The levels' rows of blocks one after another,
zlib-compressed.
"""
import argparse
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import zipfile
import zlib
from concurrent.futures import ProcessPoolExecutor

from PIL import Image, ImageChops, ImageFilter

import config

ROOT = config.ROOT
WORK = os.path.join(ROOT, "out", "private", "hd")
OUT = os.path.join(ROOT, "out", "mods")
DATA = os.path.join(ROOT, "tools", "hd_textures.json")
ARCHIVES = (".zip", ".rar", ".7z")

# PC artwork where the 360 has its own (its trigger and bumper icons), and pictures
# the mod draws in another place or size than the 360's.
SKIP = {"L1", "L2", "R1", "R2"}
SKIP_IN = {("HUB_22", "FRONTENDTEXTURES"), ("HUB_62", "FRONTENDTEXTURES"), ("HUB_37", "FRONTENDTEXTURES")}
MAX_SIDE = {"PROSTREET_LOGO": 2048, "FONT_NFS_FX": 2048}  # (twice the game's, to save memory; 4096 in the mod)


def name_hash(s):
    x = 0xFFFFFFFF
    for c in s.upper().encode("latin1"):
        x = (x * 33 + c) & 0xFFFFFFFF
    return x


def alpha_blocks(a):
    """BC4 blocks (DXT5's alpha half) of an L image whose sides are multiples of 4."""
    w, h = a.size
    px = a.tobytes()
    out = bytearray()
    flat = {}
    for y in range(0, h, 4):
        for x in range(0, w, 4):
            t = b"".join(px[(y + j) * w + x:(y + j) * w + x + 4] for j in range(4))
            b = flat.get(t)
            if b is None:
                b = flat[t] = alpha_block(t)
            out += b
    return bytes(out)


def alpha_block(t):
    hi, lo = max(t), min(t)
    if hi == lo:
        return bytes((hi, lo, 0, 0, 0, 0, 0, 0))
    best = None
    inner = [v for v in t if 0 < v < 255]
    modes = [(hi, lo)]
    if inner and len(inner) < 16:
        modes.append((min(inner), max(inner)))  # 6 values plus 0 and 255
    for a0, a1 in modes:
        if a0 > a1:
            pal = [a0, a1] + [((7 - i) * a0 + i * a1) / 7 for i in range(1, 7)]
        else:
            pal = [a0, a1] + [((5 - i) * a0 + i * a1) / 5 for i in range(1, 5)] + [0, 255]
        idx = [min(range(8), key=lambda k: abs(pal[k] - v)) for v in t]
        err = sum((pal[k] - v) ** 2 for k, v in zip(idx, t))
        if best is None or err < best[0]:
            best = (err, a0, a1, idx)
    _, a0, a1, idx = best
    bits = sum(k << (3 * i) for i, k in enumerate(idx))
    return bytes((a0, a1)) + bits.to_bytes(6, "little")


def half(im):
    """The next mip level, its colours weighted by alpha so edges keep theirs."""
    size = (max(im.width // 2, 1), max(im.height // 2, 1))
    if im.mode == "L":
        return im.resize(size, Image.BOX)
    return im.convert("RGBa").resize(size, Image.BOX).convert("RGBA")


def pad4(im):
    w, h = (im.width + 3) & ~3, (im.height + 3) & ~3
    return im if (w, h) == im.size else im.resize((w, h), Image.NEAREST)


def dxt5(im):
    import io
    b = io.BytesIO()
    pad4(im).save(b, "DDS", pixel_format="DXT5")
    return b.getvalue()[128:]


def levels_of(size):
    return max(size).bit_length()


def visible_white(im):
    r, g, b, a = im.split()
    m = a.point(lambda v: 255 if v > 8 else 0)
    return all(ImageChops.multiply(ImageChops.invert(c), m).getextrema()[1] <= 8 for c in (r, g, b))


def pack_picture(args):
    """A picture as (w, h, format, levels, compressed, raw size)."""
    path, side, image = args
    raw = open(path, "rb").read() if path else None
    im = image or Image.open(path).convert("RGBA")
    size = tuple(1 << (v - 1).bit_length() for v in im.size)
    if side and max(size) > side:
        size = tuple(v * side // max(size) for v in size)
    as_is = raw and raw[84:88] == b"DXT5" and size == im.size and struct.unpack_from("<I", raw, 28)[0] >= levels_of(size)
    if size != im.size:
        im = im.convert("RGBa").resize(size, Image.LANCZOS).convert("RGBA")
    n = levels_of(size)
    data = bytearray()
    if visible_white(im):
        fmt = 59
        if as_is:  # the alpha halves of its own blocks
            end = 128 + sum(max((size[0] >> i) + 3, 4) // 4 * (max((size[1] >> i) + 3, 4) // 4) * 16 for i in range(n))
            data = bytearray().join(raw[i:i + 8] for i in range(128, end, 16))
        else:
            a = im.getchannel("A")
            for _ in range(n):
                data += alpha_blocks(pad4(a))
                a = half(a)
    else:
        fmt = 20
        if as_is:
            end = 128 + sum(max((size[0] >> i) + 3, 4) // 4 * (max((size[1] >> i) + 3, 4) // 4) * 16 for i in range(n))
            data = raw[128:end]
        else:
            for _ in range(n):
                data += dxt5(im)
                im = half(im)
    return size[0], size[1], fmt, n, zlib.compress(bytes(data), 9), len(data)


def tight(a):
    return a.point(lambda v: 255 if v >= 64 else 0).getbbox()


def font(original, hd, ours, theirs):
    """The HD font's letters, each where the 360's own font has it (4x)."""
    out = Image.new("L", hd.size, 0)
    src, small = hd.getchannel("A"), original.getchannel("A")
    k = hd.width // original.width
    kept = redrawn = 0
    for c, (w, h, u, v, _) in ours.items():
        if not w or not h:
            continue
        box = (u * k, v * k)
        glyph = small.crop((u, v, u + w, v + h))
        own = glyph.resize((w * k, h * k), Image.BICUBIC)
        new = None
        if c in theirs:
            tw, th, tu, tv, _ = theirs[c]
            if tw and th:
                g = src.crop((tu * k, tv * k, (tu + tw) * k, (tv + th) * k))
                if (tw, th) == (w, h) and similar(g, glyph):
                    new = g
                else:  # moved or resized: put its ink where the 360's is
                    a, b = tight(g), tight(own)
                    if a and b:
                        ink = g.crop(a).resize((b[2] - b[0], b[3] - b[1]), Image.LANCZOS)
                        new = Image.new("L", own.size, 0)
                        new.paste(ink, b[:2])
                        if not similar(new, glyph):
                            new = None
        if new is None:  # (sharpened up from the 360's)
            new = own.filter(ImageFilter.GaussianBlur(k / 3)).point(lambda p: max(0, min(255, (p - 128) * k + 128)))
            redrawn += 1
        else:
            kept += 1
        out.paste(ImageChops.lighter(new, out.crop((*box, box[0] + w * k, box[1] + h * k))), box)
    white = Image.new("L", hd.size, 255)
    return Image.merge("RGBA", (white, white, white, out)), kept, redrawn


def similar(g, glyph):
    d = ImageChops.difference(g.resize(glyph.size, Image.BOX), glyph)
    n = d.width * d.height
    return (sum(v * v for v in d.tobytes()) / n) ** 0.5 < 70


def write(path, entries, blobs):
    head = 16 + 40 * len(entries)
    offs = []
    at = head
    for b in blobs:
        offs.append(at)
        at += len(b[4])
    with open(path, "wb") as f:
        f.write(b"PSTX" + struct.pack("<3I", 1, len(entries), 0))
        for key, pack, ow, oh, i in sorted(entries):
            w, h, fmt, n, z, raw = blobs[i]
            f.write(struct.pack("<2I6H5I", key, pack, w, h, ow, oh, fmt, n, offs[i], len(z), raw, 0, 0))
        for b in blobs:
            f.write(b[4])
    print(f"{os.path.relpath(path, ROOT)}: {len(entries)} textures, {len(blobs)} pictures, {at / 1e6:.1f} MB")


# ---- The mods' downloads ----

class Source:
    """A mod's download: an archive (zip with Python, others with 7-Zip) or an unpacked folder."""

    def __init__(self, path, sevenzip):
        self.path, self.sevenzip = path, sevenzip

    def names(self):
        if os.path.isdir(self.path):
            return [os.path.relpath(os.path.join(r, f), self.path).replace("\\", "/")
                    for r, _, fs in os.walk(self.path) for f in fs]
        if self.path.lower().endswith(".zip"):
            with zipfile.ZipFile(self.path) as z:
                return [n for n in z.namelist() if not n.endswith("/")]
        r = subprocess.run([self.sevenzip(), "l", "-ba", "-slt", "-sccUTF-8", self.path], capture_output=True,
                           encoding="utf-8", errors="replace")
        if r.returncode:
            raise SystemExit(f"7-Zip can't list {self.path}:\n{r.stdout}{r.stderr}")
        names, name = [], None
        for line in r.stdout.splitlines():
            if line.startswith("Path = "):
                name = line[7:].replace("\\", "/")
            elif line.startswith("Folder = ") and name is not None:
                if line[9:].strip() != "+":
                    names.append(name)
                name = None
        return names

    def read(self, name):
        if os.path.isdir(self.path):
            return open(os.path.join(self.path, name), "rb").read()
        if self.path.lower().endswith(".zip"):
            with zipfile.ZipFile(self.path) as z:
                return z.read(name)
        r = subprocess.run([self.sevenzip(), "e", "-so", self.path, name], capture_output=True)
        if r.returncode:
            raise SystemExit(f"7-Zip can't read {name} from {self.path}")
        return r.stdout

    def extract(self, pairs, dst):
        """pairs: [(name in the source, path under dst)]."""
        shutil.rmtree(dst, ignore_errors=True)
        os.makedirs(dst)
        if os.path.isdir(self.path) or self.path.lower().endswith(".zip"):
            z = None if os.path.isdir(self.path) else zipfile.ZipFile(self.path)
            for name, rel in pairs:
                out = os.path.join(dst, rel)
                os.makedirs(os.path.dirname(out), exist_ok=True)
                if z:
                    with z.open(name) as i, open(out, "wb") as o:
                        shutil.copyfileobj(i, o)
                else:
                    shutil.copyfile(os.path.join(self.path, name), out)
            return
        tmp = dst + ".tmp"
        shutil.rmtree(tmp, ignore_errors=True)
        r = subprocess.run([self.sevenzip(), "x", "-y", "-sccUTF-8", f"-o{tmp}", self.path], capture_output=True,
                           encoding="utf-8", errors="replace")
        if r.returncode:
            raise SystemExit(f"7-Zip can't unpack {self.path}:\n{r.stdout[-2000:]}{r.stderr}")
        for name, rel in pairs:
            out = os.path.join(dst, rel)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            shutil.move(os.path.join(tmp, name), out)
        shutil.rmtree(tmp, ignore_errors=True)


def ui_files(names):
    """The HD UI mod's files: what is under its assets/ folder, if it has GLOBAL/GLOBALA.BUN there."""
    roots = {n[:-len("GLOBAL/GLOBALA.BUN")] for n in names if n.upper().endswith("ASSETS/GLOBAL/GLOBALA.BUN")}
    if not roots:
        return None
    root = min(roots, key=len)
    return [(n, n[len(root):]) for n in names if n.startswith(root)]


def livery_files(names):
    """HD Liveries' 2048 set: the .dds files in a folder called 2048."""
    out = [(n, os.path.basename(n)) for n in names
           if n.lower().endswith(".dds") and os.path.basename(os.path.dirname(n)) == "2048"]
    return out or None


def find_mods(folder, sevenzip):
    found, links = {}, []
    entries = sorted(os.listdir(folder))
    for e in entries:
        p = os.path.join(folder, e)
        if not (os.path.isdir(p) or e.lower().endswith(ARCHIVES)):
            continue
        src = Source(p, sevenzip)
        names = src.names()
        for kind, pick in (("ui", ui_files), ("liveries", livery_files)):
            files = pick(names)
            if files and kind not in found:
                found[kind] = (src, files)
        if not livery_files(names) and any(os.path.basename(n).lower() == "download link.txt" for n in names):
            text = src.read(next(n for n in names if os.path.basename(n).lower() == "download link.txt"))
            links.append((e, text.decode("utf-8", "replace").strip()))
    missing = []
    if "ui" not in found:
        missing.append("HD UI: put the mod's zip (nfsmods.xyz/mod/3651) in it")
    if "liveries" not in found:
        hint = "".join(f"\n    {e} only has a link to the download: {t}" for e, t in links)
        missing.append("HD Liveries: put the archive of the mod's download (nfsmods.xyz/mod/4498), with its 2048 "
                       "folder, in it" + hint)
    if missing:
        raise SystemExit(f"the mods folder ({folder}) is missing:\n  " + "\n  ".join(missing))
    return found


# ---- The 360's fonts, from the disc ----

def disc_files(iso):
    """(file object, {path: (offset, size)}) of an Xbox 360 disc image (XDVDFS)."""
    f = open(iso, "rb")
    for base in (0, 0xFD90000, 0x2080000, 0x18300000, 0x89D80000):
        f.seek(base + 0x10000)
        d = f.read(28)
        if d[:20] == b"MICROSOFT*XBOX*MEDIA":
            break
    else:
        raise SystemExit(f"{iso} is not an Xbox 360 disc image")
    files = {}

    def walk(sec, size, pre):
        if not size:
            return
        f.seek(base + sec * 2048)
        t = f.read(size)
        stack, seen = [0], set()
        while stack:
            o = stack.pop()
            if o in seen or o + 14 > size:
                continue
            seen.add(o)
            left, right, s, z, attr, n = struct.unpack("<HHIIBB", t[o:o + 14])
            if left == 0xFFFF:
                continue
            name = t[o + 14:o + 14 + n].decode("latin1")
            if attr & 0x10:
                walk(s, z, pre + name + "/")
            else:
                files[pre + name] = (base + s * 2048, z)
            if left:
                stack.append(left * 4)
            if right:
                stack.append(right * 4)

    walk(*struct.unpack("<II", d[20:28]), "")
    return f, files


def disc_read(iso, name):
    """A file of the game's NFS archives, by its name in NFS/ZDIR.BIN (24 bytes an entry:
    name hash, archive number, sector, ..., size)."""
    f, files = disc_files(iso)
    with f:
        def read(path, off=0, size=None):
            at, z = files[path]
            f.seek(at + off)
            return f.read(z - off if size is None else size)
        z = read("NFS/ZDIR.BIN")
        key = name_hash(name)
        for i in range(0, len(z), 24):
            e = struct.unpack_from("<6I", z, i)
            if e[0] == key:
                arc = next(k for k in files if k.startswith("NFS/%02d" % e[1]))
                return read(arc, e[2] * 2048, e[4])
    raise SystemExit(f"{name} isn't on the disc")


def jdlz(d):
    if d[:4] != b"JDLZ":
        return d
    outn, inn = struct.unpack_from("<II", d, 8)
    out = bytearray()
    ip, f1, f2 = 16, 1, 1
    while ip < inn and len(out) < outn:
        if f1 == 1:
            f1 = d[ip] | 0x100
            ip += 1
        if f2 == 1:
            f2 = d[ip] | 0x100
            ip += 1
        if f1 & 1:
            if f2 & 1:
                n, dist = (d[ip + 1] | ((d[ip] & 0xF0) << 4)) + 3, (d[ip] & 0xF) + 1
            else:
                dist, n = (d[ip + 1] | ((d[ip] & 0xE0) << 3)) + 17, (d[ip] & 0x1F) + 3
            ip += 2
            for _ in range(n):
                out.append(out[-dist])
            f2 >>= 1
        else:
            out.append(d[ip])
            ip += 1
        f1 >>= 1
    return bytes(out[:outn])


def tiled(x, y, w, l):
    mac = ((x >> 5) + (y >> 5) * (w >> 5)) << (l + 7)
    mic = ((x & 7) + ((y & 0xE) << 2)) << l
    o = mac + ((mic & ~0xF) << 1) + (mic & 0xF) + ((y & 1) << 4)
    return ((o & ~0x1FF) << 3) + ((y & 16) << 7) + ((o & 0x1C0) << 2) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (o & 0x3F)


def texture_packs(d):
    """The textures of a bundle's texture packs: [dict(key, w, h, fmt, data)]."""
    out = []

    def walk(o, e):
        while o + 8 <= e:
            i, s = struct.unpack_from("<II", d, o)
            if s > e - o - 8:
                return
            if i == 0xB3300000:
                pack(o + 8, o + 8 + s)
            elif i & 0x80000000:
                walk(o + 8, o + 8 + s)
            o += 8 + s

    def pack(o, e):
        found = {"T": [], "plat": [], "data": None}

        def w(o, e):
            while o + 8 <= e:
                i, s = struct.unpack_from("<II", d, o)
                if s > e - o - 8:
                    return
                if i == 0x33310004:
                    found["T"].append((o + 8, s))
                elif i == 0x33310005:
                    found["plat"].append((o + 8, s))
                elif i in (0x33320002, 0x33320003):
                    found["data"] = o + 8
                if i & 0x80000000:
                    w(o + 8, o + 8 + s)
                o += 8 + s

        w(o, e)
        if not found["T"] or found["data"] is None:
            return
        base = (found["data"] + 4095) & ~4095
        p, s = found["T"][0]
        plat = found["plat"][0]
        end, k = p + s, 0
        while p + 89 <= end and k < plat[1] // 32:
            key = struct.unpack_from("<I", d, p + 12)[0]
            off, _, sz, _ = struct.unpack_from("<iiii", d, p + 20)
            ww, hh = struct.unpack_from("<hh", d, p + 40)
            n = d[p + 88]
            fmt = struct.unpack_from("<I", d, plat[0] + 32 * k + 20)[0]
            out.append(dict(key=key, w=ww, h=hh, fmt=fmt, data=d[base + off:base + off + sz]))
            p += 89 + n
            k += 1

    walk(0, len(d))
    return out


def texture_image(t):
    """A 360 texture (tiled, big-endian) as a PIL image (the formats the fonts use)."""
    f = t["fmt"] & 0x3F
    w, h, data = t["w"], t["h"], t["data"]
    bl, bp = {18: (4, 8), 19: (4, 16), 20: (4, 16), 6: (1, 4), 2: (1, 1), 49: (4, 16)}.get(f, (0, 0))
    if not bl:
        raise SystemExit(f"font texture in format {f} isn't supported")
    bw, bh = (w + bl - 1) // bl, (h + bl - 1) // bl
    pitch = (bw + 31) & ~31
    lg = {1: 0, 4: 2, 8: 3, 16: 4}[bp]
    o = bytearray()
    for y in range(bh):
        for x in range(bw):
            a = tiled(x, y, pitch, lg) if t["fmt"] & 0x100 else y * ((bw * bp + 255) & ~255) + x * bp
            o += data[a:a + bp].ljust(bp, b"\0")
    e = t["fmt"] >> 6 & 3
    if e == 1:
        o[0::2], o[1::2] = o[1::2], o[0::2]
    elif e == 2:
        o[0::4], o[1::4], o[2::4], o[3::4] = o[3::4], o[2::4], o[1::4], o[0::4]
    if bl == 1:
        if bp == 4:
            return Image.frombytes("RGBA", (w, h), bytes(o), "raw", "BGRA")
        return Image.frombytes("L", (w, h), bytes(o)).convert("RGBA")
    cc = {18: b"DXT1", 19: b"DXT3", 20: b"DXT5"}[f]
    hd = (b"DDS " + struct.pack("<7I", 124, 0x81007, h, w, len(o), 0, 0) + b"\0" * 44 +
          struct.pack("<II4s5I", 32, 4, cc, 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0))
    return Image.open(io.BytesIO(hd + bytes(o))).convert("RGBA")


def font_chunks(d):
    out, o = [], 0
    while o + 8 <= len(d):
        i, s = struct.unpack_from("<II", d, o)
        if i == 0x30201:
            out.append(d[o + 8:o + 8 + s])
        o += 8 + s
    return out


def letters(f, endian):
    """A font's letters: {character: (w, h, u, v, the rest of its record)}."""
    n = struct.unpack_from(endian + "H", f, 0x20A)[0]
    st = next(j for j in range(0x200, 0x300) if struct.unpack_from(endian + "H", f, j)[0] == 0x20 and
              struct.unpack_from(endian + "H", f, j + 16)[0] == 0x21)
    out = {}
    for i in range(n):
        c, w, h, u, v = struct.unpack_from(endian + "H2B2H", f, st + 16 * i)
        out[c] = (w, h, u, v, f[st + 16 * i + 8:st + 16 * i + 16])
    return out


def disc_fonts(iso, ui_dir):
    """{font name: (the 360's picture, its letters, the HD UI mod's letters)}."""
    a = jdlz(disc_read(iso, "GLOBAL\\GLOBALA.BUN"))
    b = jdlz(disc_read(iso, "GLOBAL\\GLOBALB.LZC"))
    mod = {f.upper(): os.path.join(ui_dir, "GLOBAL", f) for f in os.listdir(os.path.join(ui_dir, "GLOBAL"))}
    ma = jdlz(open(mod["GLOBALA.BUN"], "rb").read())
    mb = jdlz(open(mod["GLOBALB.LZC"], "rb").read())
    textures = texture_packs(a) + texture_packs(b)
    out = {}
    for ours, theirs in zip(font_chunks(a)[:1] + font_chunks(b), font_chunks(ma)[:1] + font_chunks(mb)):
        name = ours[:20].split(b"\0")[0].decode()
        t = next(x for x in textures if x["key"] == name_hash(name))
        out[name.lower()] = (texture_image(t), letters(ours, ">"), letters(theirs, "<"))
    return out


# ---- Main ----

def signature(*paths):
    sig = []
    for p in paths:
        if os.path.isdir(p):
            sig += [[q, os.path.getsize(q), int(os.path.getmtime(q))] for q in
                    sorted(os.path.join(r, f) for r, _, fs in os.walk(p) for f in fs)]
        else:
            sig.append([p, os.path.getsize(p), int(os.path.getmtime(p))])
    return sig


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    ap.add_argument("--force", action="store_true", help="build the packs even if they look up to date")
    a = ap.parse_args()
    tc = config.load(a.toolchains)
    mods_dir, iso = tc.path("mods"), tc.path("game.iso")
    os.makedirs(OUT, exist_ok=True)
    stamp_path = os.path.join(OUT, "hd.stamp")
    found = find_mods(mods_dir, lambda: tc.path("toolchains.7zip"))
    sig = signature(found["ui"][0].path, found["liveries"][0].path, iso, DATA, os.path.abspath(__file__))
    paks = [os.path.join(OUT, n) for n in ("hdui.pak", "hdliveries.pak")]
    if not a.force and all(map(os.path.exists, paks)) and os.path.exists(stamp_path) and \
            json.load(open(stamp_path)) == sig:
        print("HD texture packs are up to date")
        return 0

    ui_dir, liveries_dir = os.path.join(WORK, "ui"), os.path.join(WORK, "liveries")
    for kind, dst in (("ui", ui_dir), ("liveries", liveries_dir)):
        src, files = found[kind]
        print(f"unpacking {os.path.basename(src.path)} ({len(files)} files)")
        src.extract(files, dst)

    data = json.load(open(DATA))
    tex = [tuple(x) for x in data["textures"]]  # (name hash, pack name, w, h)
    best = {tuple(x[:4]): x[4] for x in data["similar"]}  # (name, pack, w, h): the mod's file
    with ProcessPoolExecutor() as pool:
        fonts = disc_fonts(iso, ui_dir)
        jobs, index, entries = [], {}, []
        for (name, pack, w, h), rel in sorted(best.items()):
            if name in SKIP or (name, pack) in SKIP_IN:
                continue
            if rel not in index:
                index[rel] = len(jobs)
                path = os.path.join(ui_dir, rel)
                if name.lower() in fonts:
                    im, ours, theirs = fonts[name.lower()]
                    im, kept, redrawn = font(im, Image.open(path).convert("RGBA"), ours, theirs)
                    print(f"{name}: {kept} letters from the mod, {redrawn} drawn up from the 360's")
                    jobs.append((None, MAX_SIDE.get(name, 0), im))
                else:
                    jobs.append((path, MAX_SIDE.get(name, 0), None))
            entries.append((name_hash(name), name_hash(pack), w, h, index[rel]))
        write(paks[0], entries, list(pool.map(pack_picture, jobs)))

        have = {t[0]: t for t in tex}
        entries, jobs = [], []
        for f in sorted(os.listdir(liveries_dir)):
            key = name_hash(f[:-4].replace(" copy", ""))
            if key in have:
                entries.append((key, 0, have[key][2], have[key][3], len(jobs)))
                jobs.append((os.path.join(liveries_dir, f), 0, None))
        write(paks[1], entries, list(pool.map(pack_picture, jobs)))
    with open(stamp_path, "w") as f:
        json.dump(sig, f)
    return 0


if __name__ == "__main__":
    sys.exit(main())
