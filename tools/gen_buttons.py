#!/usr/bin/env python3
"""Builds the PlayStation button prompts, out/mods/psbuttons.pak (read by
src/runtime/hd_textures.cpp, put in the app by build_ipa.py).

  python tools/gen_buttons.py [--toolchains <toolchain.yml>] [--force]

The pictures are those of PlayStation 3 Buttons by Aero_ (nfsmods.xyz 2445), its COLOR
set, from its download in the mods folder of toolchain.yml. The ones it doesn't have are
made from its own: the d-pad's directions are its DPAD DOWN turned, the right stick up
and down its stick with the arrow of its L3. The pack is as gen_textures.py's.

The game's names for its icons are the PlayStation version's, but not all of them for the
button in the same place, so BUTTONS goes by what each icon shows on the 360.
"""
import argparse
import io
import json
import os
import sys
import zlib

from PIL import Image

import config
import gen_textures as g

OUT = os.path.join(config.ROOT, "out", "mods", "psbuttons.pak")
STAMP = os.path.join(config.ROOT, "out", "mods", "psbuttons.stamp")
PACK = "GLOBALFRONTENDTEXTURESXENON"
STYLE = "/COLOR/DDS/"
SIDE, GAME_SIDE, LEVELS = 128, 32, 3  # (levels: down to the size of the game's own)

# The game's texture (its name, or its hash where the name isn't known): the picture.
BUTTONS = {
    "CROSS": "Cross",        # A
    "TRIANGLE": "Circle",    # B
    "SQUARE": "Square",      # X
    "CIRCLE": "Triangle",    # Y
    "L1": "L2", "R1": "R2",  # LT, RT
    "L2": "L1", "R2": "R1",  # LB, RB
    "L3": "L3", "R3": "R3",
    "START": "Start", "BACK": "Select",
    "LEFT_ANALOG": "Left Stick", "RIGHT_ANALOG": "Right Stick",
    0x0258D432: "stick up", 0xFBD55D85: "stick down",  # the right stick with an arrow
    "DPAD": "dpad",
    "DPAD_DOWN": "DPAD DOWN", "DPAD_RIGHT": "dpad right", "DPAD_UP": "dpad up", "DPAD_LEFT": "dpad left",
}


def button_files(names):
    out = {os.path.basename(n)[:-4]: n for n in names if STYLE in "/" + n and n.lower().endswith(".dds")}
    return out if {"Cross", "Circle", "Square", "Triangle"} <= set(out) else None


def find(folder, sevenzip):
    for e in sorted(os.listdir(folder)):
        p = os.path.join(folder, e)
        if os.path.isdir(p) or e.lower().endswith(g.ARCHIVES):
            src = g.Source(p, sevenzip)
            files = button_files(src.names())
            if files:
                return src, files
    raise SystemExit(f"the mods folder ({folder}) is missing:\n  PlayStation 3 Buttons: put the mod's zip "
                     "(nfsmods.xyz/mod/2445) in it")


def middle(im):
    """What is drawn in `im`, in the middle of a picture of its own."""
    im = im.crop(im.getchannel("A").getbbox())
    out = Image.new("RGBA", (SIDE, SIDE))
    out.paste(im, ((SIDE - im.width) // 2, (SIDE - im.height) // 2))
    return out


def made(image):
    """The pictures the mod doesn't have."""
    down = image("DPAD DOWN")
    out = {"dpad": middle(image("DPAD")), "dpad right": down.transpose(Image.ROTATE_90),
           "dpad up": down.transpose(Image.ROTATE_180), "dpad left": down.transpose(Image.ROTATE_270)}
    stick, press = image("Right Stick"), image("L3")
    top = press.getchannel("A").getbbox()[1]
    end = next(y for y in range(top, SIDE) if press.getchannel("A").crop((0, y, SIDE, y + 1)).getextrema()[1] < 8)
    arrow = press.crop((0, top, SIDE, end))  # (points down)
    box = stick.getchannel("A").getbbox()
    for name, shape, y in (("stick up", arrow.transpose(Image.FLIP_TOP_BOTTOM), box[1] - 4 - arrow.height),
                           ("stick down", arrow, box[3] + 4)):
        out[name] = stick.copy()
        out[name].alpha_composite(shape, (0, y))
    return out


def picture(im):
    data = bytearray()
    for _ in range(LEVELS):
        data += g.dxt5(im)
        im = g.half(im)
    return SIDE, SIDE, 20, LEVELS, zlib.compress(bytes(data), 9), len(data)


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    ap.add_argument("--force", action="store_true", help="build the pack even if it looks up to date")
    a = ap.parse_args()
    tc = config.load(a.toolchains)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    src, files = find(tc.path("mods"), lambda: tc.path("toolchains.7zip"))
    sig = g.signature(src.path, os.path.abspath(__file__), os.path.abspath(g.__file__))
    if not a.force and os.path.exists(OUT) and os.path.exists(STAMP) and json.load(open(STAMP)) == sig:
        print("PlayStation button prompts are up to date")
        return 0

    def image(name):
        return Image.open(io.BytesIO(src.read(files[name]))).convert("RGBA")

    extra = made(image)
    entries, blobs = [], []
    for name, pic in BUTTONS.items():
        key = name if isinstance(name, int) else g.name_hash(name)
        entries.append((key, g.name_hash(PACK), GAME_SIDE, GAME_SIDE, len(blobs)))
        blobs.append(picture(extra.get(pic) or image(pic)))
    g.write(OUT, entries, blobs)
    with open(STAMP, "w") as f:
        json.dump(sig, f)
    return 0


if __name__ == "__main__":
    sys.exit(main())
