"""The list of shaders and pipelines the game uses, which the app builds at its first start instead of
in the middle of the game (a new one stops it for 50 to 300 ms).

  python tools/pipeline_list.py add <record> [...]     # puts records into assets/pipelines.txt
  python tools/pipeline_list.py log <log.txt>          # how much of what a phone made is in the list
  python tools/pipeline_list.py build                  # out/pipelines.bin, for the IPA (build_ipa.py runs it)

All take --toolchains <toolchain.yml>, for the disc.

A record is what the app keeps on a phone: cache/pipelines.bin in its folder in Files. Format:
"pipelines.bin" in src/gpu/metal/metal_renderer.mm. One put at the project root (pipelines.bin) is added by
`build`, so by each IPA build. It has the game's shaders, so it isn't committed; the list is.

assets/pipelines.txt has none of the game's code: a shader is its hash, the file it is in, its place
there and the words that Direct3D fills in as the game runs (the layout of its vertices). `build` reads
the rest from your copy of the game. The files are the game's compiled effects (NFS/00GLOBAL.BIN on the
disc; named by their hash in NFS/ZDIR.BIN) and "program" (out/private/tu2/image.bin: Direct3D's own).
"""
import argparse
import os
import re
import struct

import config
from gen_textures import disc_files

ROOT = config.ROOT
LIST = os.path.join(ROOT, "assets", "pipelines.txt")
IMAGE = os.path.join(ROOT, "out", "private", "tu2", "image.bin")
OUT = os.path.join(ROOT, "out", "pipelines.bin")
PHONE = os.path.join(ROOT, "pipelines.bin")
HEAD = b"PSPL" + struct.pack("<I", 3)
EFFECT = bytes.fromhex("A3D70141")  # what a compiled effect starts with


def sources(iso):
    """{name: contents} of the files with the game's shaders."""
    f, files = disc_files(iso)
    out = {}
    with f:
        at, size = files["NFS/ZDIR.BIN"]
        f.seek(at)
        index = f.read(size)
        for i in range(0, len(index) - 23, 24):
            name, archive, sector, _, size, _ = struct.unpack_from("<6I", index, i)
            if archive == 0:
                f.seek(files["NFS/00GLOBAL.BIN"][0] + sector * 2048)
                if f.read(4) == EFFECT:
                    out[f"{name:08X}"] = EFFECT + f.read(size - 4)
    if not out:
        raise SystemExit(f"{iso}: no compiled effects found in NFS/00GLOBAL.BIN")
    out["program"] = open(IMAGE, "rb").read()  # (last: by far the largest to search)
    return out


def read(path):
    """Shaders by hash (the whole record) and pipelines, in order. A record cut short at its end is left out."""
    d = open(path, "rb").read()
    if d[:8] != HEAD:
        raise SystemExit(f"{path}: not a version 3 pipeline record")
    shaders, pipes, i = {}, {}, 8
    while i < len(d):
        if d[i] == ord("S") and i + 17 <= len(d):
            h, _, n = struct.unpack_from("<QII", d, i + 1)
            end = i + 17 + 4 * n
            if end > len(d):
                break
            shaders[h] = d[i:end]
        elif d[i] == ord("P"):
            end = i + 97
            if end > len(d):
                break
            pipes[d[i + 1:end]] = True
        else:
            break
        i = end
    return shaders, pipes


def fnv(b, h=1469598103934665603):  # metal_renderer.mm's Fnv
    for c in b:
        h = ((h ^ c) * 1099511628211) & (2 ** 64 - 1)
    return h


def pixel_key(p):  # its PixelKey: what the log names a pixel shader by
    h = struct.unpack_from("<Q", p, 8)[0]
    for v in struct.unpack_from("<4I", p, 16):
        h = fnv(struct.pack("<Q", v), h)
    return h


def place(src, words):
    """(file, offset, {word: value} where it differs there) of a shader. None: not in the game's files."""
    n = len(words)
    b = struct.pack(f">{n}I", *words)
    for name, d in src.items():
        at = d.find(b)
        if at >= 0:
            return name, at, {}
    best = None
    for name, d in src.items():
        if name == "program" and best:
            break
        starts = set()
        for run in (6, 4, 3, 2):  # runs of its instructions (12 bytes) that are in the file place the rest
            for k in range(0, len(b) - 12 * run + 1, 12):
                part = b[k:k + 12 * run]
                if part.count(0) > len(part) * 3 // 4:
                    continue
                i, tries = d.find(part), 0
                while i >= 0 and tries < 400:
                    if 0 <= i - k <= len(d) - len(b):
                        starts.add(i - k)
                    i, tries = d.find(part, i + 1), tries + 1
            if starts:
                break
        for o in starts:
            there = struct.unpack_from(f">{n}I", d, o)
            diff = {i: words[i] for i in range(n) if there[i] != words[i]}
            if len(diff) <= n // 3 and (best is None or len(diff) < len(best[2])):
                best = name, o, diff
    return best


def load():
    """assets/pipelines.txt: {hash: (stage, words, file, offset, {word: value})}, {pipeline: True}."""
    shaders, pipes = {}, {}
    if os.path.exists(LIST):
        for line in open(LIST, encoding="ascii"):
            f = line.split()
            if f and f[0] == "S":
                diff = dict((int(i), int(v, 16)) for i, v in (x.split(":") for x in f[6:]))
                shaders[int(f[1], 16)] = int(f[2]), int(f[3]), f[4], int(f[5], 16), diff
            elif f and f[0] == "P":
                pipes[bytes.fromhex(f[1])] = True
    return shaders, pipes


def add(paths, src):
    shaders, pipes = load()
    for path in paths:
        s, p = read(path)
        before, left = len(pipes), set()
        for h, r in s.items():
            if h in shaders:
                continue
            _, stage, n = struct.unpack_from("<QII", r, 1)
            at = place(src, struct.unpack(f"<{n}I", r[17:]))
            if at:
                shaders[h] = stage, n, *at
            else:
                left.add(h)
        for k in p:
            if not left & set(struct.unpack_from("<QQ", k)):
                pipes[k] = True
        print(f"{path}: {len(p)} pipelines, {len(pipes) - before} new"
              + (f"; {len(left)} shaders aren't in the game's files, left out" if left else ""))
    used = {h for p in pipes for h in struct.unpack_from("<QQ", p)}
    with open(LIST, "w", encoding="ascii", newline="\n") as f:
        f.write("# Made by tools/pipeline_list.py, which says what this is.\n")
        for h, (stage, n, name, at, diff) in shaders.items():
            if h in used:
                f.write(" ".join([f"S {h:016X} {stage} {n} {name} {at:X}"] + [f"{i}:{v:X}" for i, v in diff.items()]) + "\n")
        for p in pipes:
            f.write(f"P {p.hex().upper()}\n")
    print(f"assets/pipelines.txt: {len(pipes)} pipelines, {len(used)} shaders")


def build(src):
    if os.path.exists(PHONE):
        add([PHONE], src)
    shaders, pipes = load()
    out = [HEAD]
    for h, (stage, n, name, at, diff) in shaders.items():
        if name not in src or at + 4 * n > len(src[name]):
            raise SystemExit(f"shader {h:016X}: no {name} with it in your copy of the game: another version?")
        words = list(struct.unpack_from(f">{n}I", src[name], at))
        for i, v in diff.items():
            words[i] = v
        got = 1469598103934665603 ^ stage  # DecodeShader's hash
        for w in words:
            got = ((got ^ w) * 1099511628211) & (2 ** 64 - 1)
        if got != h:
            raise SystemExit(f"shader {h:016X} isn't at {at:X} in {name}: another version of the game?")
        out.append(b"S" + struct.pack("<QII", h, stage, n) + struct.pack(f"<{n}I", *words))
    out += [b"P" + p for p in pipes]
    with open(OUT, "wb") as f:
        f.write(b"".join(out))
    print(f"out/pipelines.bin: {len(pipes)} pipelines, {len(shaders)} shaders, {os.path.getsize(OUT) >> 10} KiB")


def compare(log):
    shaders, pipes = load()
    text = open(log, encoding="utf-8", errors="replace").read()
    keys, pixel = {fnv(p) for p in pipes}, {pixel_key(p) for p in pipes}
    made = {int(k, 16) for k in re.findall(r"new pipeline (\w{16})", text)}
    built = {(k, int(h, 16)) for k, h in re.findall(r"compiled (vertex|pixel) shader (\w{16})", text)}
    print(f"pipelines named in the log: {len(made)}, in the list: {len(made & keys)}")
    print(f"shaders named in the log: {len(built)}, in the list: "
          f"{sum(h in (shaders if k == 'vertex' else pixel) for k, h in built)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    config.add_argument(ap)
    ap.add_argument("what", choices=("add", "log", "build"))
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    if (a.what == "add" and not a.files) or (a.what == "log" and len(a.files) != 1) or (a.what == "build" and a.files):
        ap.error(f"{a.what}: see --help for the files it takes")
    if a.what == "log":
        compare(a.files[0])
        return
    src = sources(config.load(a.toolchains).path("game.iso"))
    if a.what == "add":
        add(a.files, src)
    else:
        build(src)


if __name__ == "__main__":
    main()
