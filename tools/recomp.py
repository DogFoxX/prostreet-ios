#!/usr/bin/env python3
"""Full recompilation pipeline for the game with Title Update 2 applied (the
only build the app runs).

  python tools/tu2.py        # first: the disc's default.xex with TU2 applied
  python tools/recomp.py     # (both take --toolchains <toolchain.yml>)

1. XenonAnalyse out/private/tu2/default.xex -> out/recomp/switch_tables.toml,
   plus recomp/manual_switch_tables.toml
2. XenonRecomp recomp/prostreet.toml -> out/recomp/ppc
3. summarises warnings/errors from out/recomp/recomp.log (exit 1 on errors)

extract_xex (reading default.xex out of the ISO) is used by tools/tu2.py.
"""
import argparse
import bisect
import os
import re
import shutil
import struct
import subprocess
import sys
from collections import Counter

import config

ROOT = config.ROOT
BASES = (0xFD90000, 0x2080000, 0x18300000, 0)


def extract_xex(iso, dst):
    with open(iso, "rb") as f:
        for base in BASES:
            f.seek(base + 32 * 2048)
            vd = f.read(28)
            if vd[:20] == b"MICROSOFT*XBOX*MEDIA":
                break
        else:
            raise SystemExit("not an Xbox 360 ISO")
        root, size = struct.unpack("<II", vd[20:28])
        f.seek(base + root * 2048)
        table = f.read(size)

        def walk(off):
            if off + 14 > len(table):
                return
            l, r, sec, sz, _attr, nl = struct.unpack("<HHIIBB", table[off:off + 14])
            if l == 0xFFFF:
                return
            if l:
                yield from walk(l * 4)
            yield table[off + 14:off + 14 + nl].decode(), sec, sz
            if r:
                yield from walk(r * 4)

        for name, sec, sz in walk(0):
            if name.lower() == "default.xex":
                f.seek(base + sec * 2048)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                with open(dst, "wb") as o:
                    o.write(f.read(sz))
                return
    raise SystemExit("default.xex not found on the disc")


# The recompiler emits the PowerPC memory barriers as comments only. The
# console orders memory weakly, as ARM does, and the game relies on these to
# publish data between threads (job threads, producer/consumer queues). x86
# hides the omission (stores are not reordered there); on the iPhone it does
# not. Each becomes a fence: sync a full one, lwsync and eieio acquire/release
# (they do not order a store before a later load).
FENCES = {"sync": "__ATOMIC_SEQ_CST", "lwsync": "__ATOMIC_ACQ_REL", "eieio": "__ATOMIC_ACQ_REL"}
FENCE_RE = re.compile(r"(\t// (sync|lwsync|eieio) )(\r?\n)(?!\t__atomic_thread_fence)")


def add_fences(ppc):
    total = 0
    for f in sorted(os.listdir(ppc)):
        if not f.endswith(".cpp"):
            continue
        path = os.path.join(ppc, f)
        with open(path, newline="") as h:
            src = h.read()
        out, n = FENCE_RE.subn(lambda m: f"{m.group(1)}{m.group(3)}\t__atomic_thread_fence({FENCES[m.group(2)]});{m.group(3)}",
                               src)
        if n:
            total += n
            with open(path, "w", newline="") as h:
                h.write(out)
    return total


def lost_branches(ppc, image):
    """Branches the recompiler could not place: it leaves "// ERROR <target>" and
    a bare return, with no warning. Returns those in routines without .pdata,
    whose end is guessed: give such a routine its size in recomp/prostreet.toml.
    (A target inside a .pdata function comes from exception-table words or
    handlers taken for code; the function itself is whole.)"""
    with open(image, "rb") as f:
        img = f.read()
    pe = struct.unpack_from("<I", img, 0x3C)[0]
    sections = pe + 24 + struct.unpack_from("<H", img, pe + 20)[0]
    known = []
    for i in range(struct.unpack_from("<H", img, pe + 6)[0]):
        s = img[sections + i * 40:sections + i * 40 + 40]
        if s[:8].rstrip(b"\0") == b".pdata":
            size, va = struct.unpack_from("<II", s, 8)
            for k in range(va, va + size, 8):
                start, info = struct.unpack_from(">II", img, k)
                if start:
                    known.append((start, start + ((info >> 8) & 0x3FFFFF) * 4))
    if not known:
        raise SystemExit("no .pdata in the image: lost branches cannot be checked")
    known.sort()
    starts = [a for a, _ in known]
    lost = []
    for f in sorted(os.listdir(ppc)):
        if not f.endswith(".cpp"):
            continue
        fn = "?"
        with open(os.path.join(ppc, f)) as h:
            for line in h:
                if line.startswith("PPC_FUNC_IMPL("):
                    fn = line[len("PPC_FUNC_IMPL("):].split(")")[0]
                elif "// ERROR " in line:
                    target = int(line.split("// ERROR ")[1].split()[0].rstrip(":"), 16)
                    i = bisect.bisect_right(starts, target) - 1
                    if i < 0 or target >= known[i][1]:
                        lost.append(f"{fn}: branch to {target:08X} became a return")
    return lost


def cut_short(ppc):
    """Routines whose last instruction can fall through: a conditional return or
    branch. The recompiler took that for their end, with no warning, so the code
    after it never runs (memset lost its last two stores this way). Give such a
    routine its size in recomp/prostreet.toml. (Ending on a call is fine: those
    calls, throw and exit, never return.)"""
    cut = []
    for f in sorted(os.listdir(ppc)):
        if not f.endswith(".cpp"):
            continue
        fn, last = None, ""
        with open(os.path.join(ppc, f)) as h:
            for line in h:
                if line.startswith("PPC_FUNC_IMPL("):
                    fn, last = line[len("PPC_FUNC_IMPL("):].split(")")[0], ""
                elif line.startswith("\t// ") and not line.startswith("\t// ERROR"):
                    last = line[4:].strip()
                elif line.startswith("}") and fn:
                    op = last.split()[0] if last else ""
                    if op.startswith("b") and op not in ("b", "bl", "blr", "bctr", "bctrl"):
                        cut.append(f"{fn}: ends on \"{last}\", the code after it is lost")
                    fn = None
    return cut


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    a = ap.parse_args()
    XR = config.load(a.toolchains).xenonrecomp
    exe = ".exe" if os.name == "nt" else ""
    analyse = os.path.join(XR, "build", "XenonAnalyse", "XenonAnalyse" + exe)
    recomp = os.path.join(XR, "build", "XenonRecomp", "XenonRecomp" + exe)
    out = os.path.join(ROOT, "out", "recomp")
    private = os.path.join(ROOT, "out", "private", "tu2")
    xex = os.path.join(private, "default.xex")
    if not os.path.exists(xex):
        raise SystemExit("out/private/tu2/default.xex is missing; run tools/tu2.py first")
    tables = os.path.join(out, "switch_tables.toml")
    os.makedirs(out, exist_ok=True)
    subprocess.run([analyse, xex, tables], check=True, capture_output=True)
    with open(tables, "a") as t, open(os.path.join(ROOT, "recomp", "manual_switch_tables.toml")) as m:
        t.write("\n# ---- MANUAL (recomp/manual_switch_tables.toml) ----\n" + m.read())

    ppc = os.path.join(out, "ppc")
    log = os.path.join(out, "recomp.log")
    image = os.path.join(private, "image.bin")
    if not os.path.exists(image):
        subprocess.run([os.path.join(ROOT, "out", "xexdump" + exe), xex, image], check=True)
    # Word-table switches XenonAnalyse misses (their labels must not become functions).
    inline = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "find_inline_switches.py"), image, tables],
                            check=True, capture_output=True, text=True)
    with open(tables, "a") as t:
        t.write("\n# ---- GENERATED (tools/find_inline_switches.py) ----\n" + inline.stdout)
    print(inline.stdout.splitlines()[0].lstrip("# "))
    # Code pointers are recomputed from scratch every run, so stale entries drop out.
    pointers_file = os.path.join(ROOT, "recomp", "code_pointers.txt")
    pointers = set()
    base_toml = open(os.path.join(ROOT, "recomp", "prostreet.toml")).read()
    gen_toml = os.path.join(ROOT, "recomp", ".prostreet.gen.toml")

    # Recompile, then look for code pointers that are not function starts yet;
    # add them as analysed functions (size 0) and repeat until none are new.
    for rnd in range(4):
        extra = "".join(f"    {{ address = {p}, size = 0 }},\n" for p in sorted(pointers))
        with open(gen_toml, "w") as g:
            g.write(base_toml.replace("functions = [\n", "functions = [\n" + extra, 1))
        shutil.rmtree(ppc, ignore_errors=True)
        os.makedirs(ppc)
        with open(log, "w") as lf:
            subprocess.run([recomp, gen_toml, os.path.join(XR, "XenonUtils", "ppc_context.h")], check=True,
                           stdout=lf, stderr=subprocess.STDOUT)
        found = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "find_code_pointers.py"),
                                "--skip-reloc", image,
                                os.path.join(ppc, "ppc_func_mapping.cpp"), tables], check=True,
                               capture_output=True, text=True).stdout.split()
        new = set(found) - pointers
        print(f"round {rnd + 1}: {len(pointers)} code-pointer functions, {len(new)} new")
        if not new:
            break
        pointers |= new
    with open(pointers_file, "w") as f:
        f.write("# Function entry points known only from code pointers (tools/find_code_pointers.py).\n")
        f.write("# Generated by tools/recomp.py; recompiled as analysed functions.\n")
        f.write("".join(p + "\n" for p in sorted(pointers)))

    print(f"memory barriers made fences: {add_fences(ppc)}")

    lines = [l.strip() for l in open(log) if l.strip() and not l.startswith("Recompiling functions")]
    kinds = Counter(re.sub(r"[0-9A-F]{8}", "X", l) for l in lines)
    files = len(os.listdir(ppc))
    print(f"generated {files} files in {os.path.relpath(ppc, ROOT)}")
    for k, n in kinds.most_common():
        print(f"  {n:6d}  {k}")
    lost = lost_branches(ppc, image) + cut_short(ppc)
    for l in lost:
        print(f"  ERROR {l}")
    if not kinds and not lost:
        print("  no warnings or errors")
    return 1 if kinds or lost else 0


if __name__ == "__main__":
    sys.exit(main())
