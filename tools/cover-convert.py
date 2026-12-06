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
#   u16      width   (even, 2..72; firmware older than 0.23 Long v22 only takes up to 64)
#   u16      height  (1..72)
#   u16      ncolors (1..64)
#   u16      0
#   u16[n]   palette, GBA BGR555
#   u8[w*h]  palette indices, row-major, top row first
#
# Usage: cover-convert.py <covers dir> <output dir> [--size 72] [--colors 64]
#        cover-convert.py --preview file.img out.png [--scale 4]
# Needs Pillow.

import argparse, os, struct, sys
from PIL import Image, ImageFilter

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

def to555(im):
    """Snaps the colors to what the GBA shows (5 bits per channel)."""
    return im.point(lambda v: (v >> 3) * 255 // 31)

def encode(im, colors=64):
    """Encodes an RGB picture (already at its final size) as a .img file.

    The downscaled box art goes soft, so it gets a light sharpening. The palette is picked with
    k-means among the GBA's own 15 bit colors and there is no dithering: on a 72 pixel picture the
    dither noise looks like jagged, grainy edges on the small screen."""
    w, h = im.width & ~1, im.height
    im = im.crop((0, 0, w, h)).filter(ImageFilter.UnsharpMask(radius=0.6, percent=60, threshold=1))
    q = to555(im).quantize(colors=colors, method=Image.Quantize.MAXCOVERAGE, kmeans=4,
                           dither=Image.Dither.NONE)
    pal = q.getpalette()[: colors * 3]
    pix = q.tobytes()                     # (palette indices, row-major)
    n = min(len(pal) // 3, max(pix) + 1)
    out = bytearray(b"SFWA")
    out += struct.pack("<HHHH", w, h, n, 0)
    for i in range(n):
        r, g, b = pal[i * 3: i * 3 + 3]
        out += struct.pack("<H", (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10))
    return bytes(out + pix)

def to_img(im, size, colors):
    return encode(im.crop(CROP).resize((size, size), Image.LANCZOS), colors)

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
    ap.add_argument("--size", type=int, default=72)
    ap.add_argument("--colors", type=int, default=64)
    ap.add_argument("--preview", action="store_true")
    ap.add_argument("--scale", type=int, default=4)
    a = ap.parse_args()

    if a.preview:
        im = img_to_image(a.src)
        im.resize((im.width * a.scale, im.height * a.scale), Image.NEAREST).save(a.dst)
        return
    if not a.src or not a.dst or a.size > 72 or a.size % 2 or a.colors > 64:
        ap.error("need <covers dir> <output dir>, size even and <= 72, colors <= 64")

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
