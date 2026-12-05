#!/usr/bin/env python3
#
# Converts GBARunner2 style cover files (covers/<A>/<B>/<GAMECODE>.bin, raw 256x192 BGR555) into
# the cover files SuperFW reads: /.superfw/art/<A>/<B>/<GAMECODE>.img
#
# The firmware looks the cover up by the game code in the ROM header, so it does not matter how
# the ROM file is named.
#
# .img format (same header as SuperFW Next's box art, all integers little-endian):
#   char[4]  "SFWA"
#   u16      width   (even, 2..64)
#   u16      height  (1..64)
#   u16      ncolors (1..64)
#   u16      0
#   u16[n]   palette, GBA BGR555
#   u8[w*h]  palette indices, row-major, top row first
#
# Usage: cover-convert.py <covers dir> <output dir> [--size 64] [--colors 64]
#        cover-convert.py --preview file.img out.png [--scale 4]
# Needs Pillow.

import argparse, os, struct, sys
from PIL import Image

# Where the box sits in the 256x192 GBARunner2 picture (the rest is a blurred background)
CROP = (46, 14, 206, 174)

def load_bin(path):
    data = open(path, "rb").read()
    if len(data) != 256 * 192 * 2:
        raise ValueError("not a 256x192 BGR555 file")
    px = struct.unpack("<%dH" % (256 * 192), data)
    im = Image.new("RGB", (256, 192))
    im.putdata([((c & 31) * 255 // 31, ((c >> 5) & 31) * 255 // 31, ((c >> 10) & 31) * 255 // 31) for c in px])
    return im

def to_img(im, size, colors):
    im = im.crop(CROP).resize((size, size), Image.LANCZOS)
    q = im.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG)
    pal = q.getpalette()[: colors * 3]
    n = len(pal) // 3
    used = max(q.getdata()) + 1
    n = min(n, used)
    out = bytearray(b"SFWA")
    out += struct.pack("<HHHH", size, size, n, 0)
    for i in range(n):
        r, g, b = pal[i * 3: i * 3 + 3]
        out += struct.pack("<H", (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10))
    out += bytes(q.getdata())
    return bytes(out)

def img_to_image(path):
    d = open(path, "rb").read()
    assert d[:4] == b"SFWA"
    w, h, n, _ = struct.unpack("<HHHH", d[4:12])
    pal = struct.unpack("<%dH" % n, d[12:12 + n * 2])
    pix = d[12 + n * 2: 12 + n * 2 + w * h]
    im = Image.new("RGB", (w, h))
    im.putdata([((pal[p] & 31) * 255 // 31, ((pal[p] >> 5) & 31) * 255 // 31, ((pal[p] >> 10) & 31) * 255 // 31) for p in pix])
    return im

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src", nargs="?")
    ap.add_argument("dst", nargs="?")
    ap.add_argument("--size", type=int, default=64)
    ap.add_argument("--colors", type=int, default=64)
    ap.add_argument("--preview", action="store_true")
    ap.add_argument("--scale", type=int, default=4)
    a = ap.parse_args()

    if a.preview:
        im = img_to_image(a.src)
        im.resize((im.width * a.scale, im.height * a.scale), Image.NEAREST).save(a.dst)
        return
    if not a.src or not a.dst or a.size > 64 or a.size % 2 or a.colors > 64:
        ap.error("need <covers dir> <output dir>, size even and <= 64, colors <= 64")

    count = skipped = 0
    for root, _, files in os.walk(a.src):
        for f in sorted(files):
            code, ext = os.path.splitext(f)
            if ext.lower() != ".bin" or len(code) != 4:
                skipped += 1        # folder.bin, unknown.bin...
                continue
            try:
                data = to_img(load_bin(os.path.join(root, f)), a.size, a.colors)
            except Exception as e:
                print("skip", f, e)
                skipped += 1
                continue
            outdir = os.path.join(a.dst, code[0], code[1])
            os.makedirs(outdir, exist_ok=True)
            with open(os.path.join(outdir, code + ".img"), "wb") as o:
                o.write(data)
            count += 1
    print("converted %d covers, skipped %d" % (count, skipped))

if __name__ == "__main__":
    main()
