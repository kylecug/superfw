#!/usr/bin/env python3
#
# Builds the pictures SuperFW shows in the cover panel for things that have no cover: a picture
# of the console for each type of ROM, and icons for save files, firmware, other files and folders.
# They are written as /.superfw/art/sys/<type>.img (same format as cover-convert.py, with
# transparency: palette index 0 is "see through", the menu draws the theme color there).
#
# The pictures come from Wikimedia Commons: the console photos are by Evan-Amos (public domain),
# the icons are from the Tango icon library (public domain).
#
# Usage: system-art.py <output dir, e.g. <sd root>/.superfw/art> [--cache dir]
# Needs Pillow.

import argparse, io, os, struct, sys, time, urllib.parse, urllib.request
from PIL import Image, ImageDraw, ImageFilter

UA = {"User-Agent": "superfw-cover-fetch/1.0 (open-source firmware tooling)"}
URL = "https://commons.wikimedia.org/wiki/Special:FilePath/%s?width=%d"

# type -> (Commons file name, kind). kind "photo": white background gets removed.
TYPES = {
    "gba":  ("Nintendo-Game-Boy-Advance-Purple-FL.jpg", "photo"),
    "gb":   ("Game-Boy-FL.jpg", "photo"),
    "gbc":  ("Nintendo-Game-Boy-Color-FL.jpg", "photo"),
    "nes":  ("Nintendo-Entertainment-System-NES-Console-FL.jpg", "photo"),
    "sms":  ("Sega-Master-System-Console-FL.jpg", "photo"),
    "gg":   ("Game-Gear-Handheld.jpg", "photo"),
    "sg":   ("Sega-SG-1000-Console-FL.jpg", "photo"),
    "sv":   ("Watara-Supervision-Tilted.jpg", "photo"),
    "ngp":  ("Neo-Geo-Pocket-Anthra-Left.jpg", "photo"),
    "ngc":  ("Neo-Geo-Pocket-Color-Blue-Left.jpg", "photo"),
    "pce":  ("PC-Engine-Console-Set.jpg", "photo"),
    "ws":   ("WonderSwan-Black-Left.jpg", "photo"),
    "wsc":  ("WonderSwan-Color-Blue-Left.jpg", "photo"),
    "sav":  ("Media-floppy.svg", "icon"),
    "fw":   ("Media-flash.svg", "icon"),
    "file": ("Text-x-generic.svg", "icon"),
    "dir":  ("Folder.svg", "icon"),
}

def fetch(name, width, tries=5):
    url = URL % (urllib.parse.quote(name), width)
    for i in range(tries):
        try:
            return urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=60).read()
        except Exception as e:
            print("   retry (%s)" % e)
            time.sleep(10 * (i + 1))
    raise RuntimeError("cannot download " + name)

def remove_white(im):
    """RGBA image where the (nearly) white background around the object is transparent."""
    im = im.convert("RGB")
    near = im.point(lambda v: 255 if v >= 228 else 0).convert("L")
    # a pixel is background only if all channels are near white
    r, g, b = im.split()
    mask = Image.new("L", im.size, 0)
    px_r, px_g, px_b, px_m = r.load(), g.load(), b.load(), mask.load()
    w, h = im.size
    for y in range(h):
        for x in range(w):
            if px_r[x, y] >= 228 and px_g[x, y] >= 228 and px_b[x, y] >= 228:
                px_m[x, y] = 255
    # keep only the background that touches the border (white parts of the object stay)
    ImageDraw.floodfill(mask, (0, 0), 128, thresh=0)
    for x, y in ((w - 1, 0), (0, h - 1), (w - 1, h - 1), (w // 2, 0), (w // 2, h - 1), (0, h // 2), (w - 1, h // 2)):
        if mask.getpixel((x, y)) == 255:
            ImageDraw.floodfill(mask, (x, y), 128, thresh=0)
    alpha = mask.point(lambda v: 0 if v == 128 else 255)
    alpha = alpha.filter(ImageFilter.MinFilter(5))        # eat the light fringe around the object
    out = im.convert("RGBA")
    out.putalpha(alpha)
    return out

def to_img(im, size=64, colors=63):
    bbox = im.getchannel("A").point(lambda v: 255 if v > 16 else 0).getbbox() or (0, 0) + im.size
    im = im.crop(bbox)
    s = (size - 2) / max(im.size)
    w, h = max(2, round(im.width * s)), max(2, round(im.height * s))
    im = im.resize((w, h), Image.LANCZOS)
    w &= ~1
    im = im.crop((0, 0, w, h))
    alpha = im.getchannel("A")
    rgb = Image.new("RGB", im.size, (128, 128, 128))
    rgb.paste(im, mask=alpha)
    q = rgb.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG)
    pal = q.getpalette()[: colors * 3]
    n = len(pal) // 3
    pix = []
    for p, a in zip(q.get_flattened_data() if hasattr(q, "get_flattened_data") else q.getdata(),
                    alpha.get_flattened_data() if hasattr(alpha, "get_flattened_data") else alpha.getdata()):
        pix.append(p + 1 if a >= 128 else 0)
    n = min(n, max(pix))
    out = bytearray(b"SFWA") + struct.pack("<HHHH", w, h, n + 1, 1)     # reserved = 1: index 0 is transparent
    out += struct.pack("<H", 0)
    for i in range(n):
        r, g, b = pal[i * 3: i * 3 + 3]
        out += struct.pack("<H", (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10))
    return bytes(out + bytes(pix))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--cache", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".cover-cache"))
    ap.add_argument("--only")
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "sys"), exist_ok=True)
    os.makedirs(a.cache, exist_ok=True)

    for t, (name, kind) in TYPES.items():
        if a.only and t not in a.only.split(","):
            continue
        cp = os.path.join(a.cache, "sys-" + name + ".png")
        if not os.path.exists(cp):
            print("downloading", name)
            data = fetch(name, 700 if kind == "photo" else 512)
            Image.open(io.BytesIO(data)).convert("RGBA" if kind == "icon" else "RGB").save(cp)
            time.sleep(3)
        im = Image.open(cp)
        im = remove_white(im) if kind == "photo" else im.convert("RGBA")
        open(os.path.join(a.out, "sys", t + ".img"), "wb").write(to_img(im))
        print("  sys/%s.img" % t)

if __name__ == "__main__":
    main()
