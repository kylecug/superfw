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
from PIL import Image, ImageDraw, ImageFilter, ImageStat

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

def to555(im):
    """Snaps the colors to what the GBA shows (5 bits per channel)."""
    return im.point(lambda v: (v >> 3) * 255 // 31)

def to_img(im, size=72, colors=63):
    bbox = im.getchannel("A").point(lambda v: 255 if v > 16 else 0).getbbox() or (0, 0) + im.size
    im = im.crop(bbox)
    s = (size - 2) / max(im.size)
    w, h = max(2, round(im.width * s)), max(2, round(im.height * s))
    im = im.resize((w, h), Image.LANCZOS)
    w &= ~1
    im = im.crop((0, 0, w, h))
    mask = im.getchannel("A").point(lambda v: 255 if v >= 128 else 0)
    # Light sharpening (the downscale goes soft); the see-through pixels get the average color of
    # the object so they do not take palette entries. The palette is picked with k-means among the
    # GBA's 15 bit colors, without dithering (dither noise looks grainy/jagged on the small screen).
    rgb = im.convert("RGB").filter(ImageFilter.UnsharpMask(radius=0.6, percent=60, threshold=1))
    fill = Image.new("RGB", im.size, tuple(int(v) for v in ImageStat.Stat(rgb, mask).mean))
    fill.paste(rgb, mask=mask)
    q = to555(fill).quantize(colors=colors, method=Image.Quantize.MAXCOVERAGE, kmeans=4,
                             dither=Image.Dither.NONE)
    pal = q.getpalette()[: colors * 3]
    pix = bytes(p + 1 if m else 0 for p, m in zip(q.tobytes(), mask.tobytes()))
    n = min(len(pal) // 3, max(pix))
    out = bytearray(b"SFWA") + struct.pack("<HHHH", w, h, n + 1, 1)     # reserved = 1: index 0 is transparent
    out += struct.pack("<H", 0)
    for i in range(n):
        r, g, b = pal[i * 3: i * 3 + 3]
        out += struct.pack("<H", (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10))
    return bytes(out + pix)

def draw_image_icon(size=288):
    """The "picture" cover (for .bmp / .jpg files), drawn here: no download needed."""
    S = size
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    m = S // 12
    d.rounded_rectangle([m, m + S // 14, S - m, S - m - S // 14], radius=S // 16, fill=(245, 245, 245, 255),
                        outline=(70, 75, 90, 255), width=S // 24)
    p = m + S // 14
    box = [p, p + S // 22, S - p, S - p - S // 22]
    d.rectangle(box, fill=(120, 190, 245, 255))
    d.ellipse([S * 0.62, S * 0.26, S * 0.78, S * 0.42], fill=(250, 220, 60, 255))
    base = box[3]
    d.polygon([(box[0], base), (S * 0.34, S * 0.40), (S * 0.62, base)], fill=(90, 130, 100, 255))
    d.polygon([(S * 0.38, base), (S * 0.62, S * 0.50), (box[2], base)], fill=(60, 170, 70, 255))
    return im

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--cache", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".cover-cache"))
    ap.add_argument("--only")
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "sys"), exist_ok=True)
    os.makedirs(a.cache, exist_ok=True)

    if not a.only or "img" in a.only.split(","):
        open(os.path.join(a.out, "sys", "img.img"), "wb").write(to_img(draw_image_icon()))
        print("  sys/img.img")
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
