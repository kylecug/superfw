#!/usr/bin/env python3
"""Converts pictures (png, jpg, gif, bmp...) to the BMPs the in-game image guide shows.

  img2bmp.py <source file or folder> <output folder> [--size 240x160] [--dither]

Output: 8-bit BMP with an optimal 256 color palette (exact if the picture has 256 colors or
fewer, as GBA screenshots usually do), shrunk to fit 240x160 if bigger (never enlarged: the
console enlarges small pictures by a whole factor itself). Put the BMPs in a folder named like the
ROM (without extension), next to the ROM: /GBA/Game.gba -> /GBA/Game/01.bmp, 02.bmp ...
The console sorts them in natural order (2.bmp before 10.bmp).
"""
import argparse, os, sys
from PIL import Image

EXTS = ('.png', '.jpg', '.jpeg', '.gif', '.bmp', '.webp', '.tif', '.tiff')

def convert(src, dst, size, dither):
    im = Image.open(src)
    im = im.convert('RGBA') if im.mode in ('RGBA', 'LA', 'P') else im.convert('RGB')
    if im.mode == 'RGBA':                       # (transparency on black)
        bg = Image.new('RGB', im.size, (0, 0, 0))
        bg.paste(im, mask=im.split()[3])
        im = bg
    w, h = im.size
    if w > size[0] or h > size[1]:
        s = min(size[0] / w, size[1] / h)
        im = im.resize((max(1, int(w * s)), max(1, int(h * s))), Image.LANCZOS)
    colors = im.getcolors(256)
    if colors is not None:
        pal = im.convert('P', palette=Image.ADAPTIVE, colors=256)      # exact
    else:
        pal = im.quantize(256, method=Image.Quantize.MEDIANCUT,
                          dither=Image.Dither.FLOYDSTEINBERG if dither else Image.Dither.NONE)
    pal.save(dst, format='BMP')
    return im.size, len(colors) if colors is not None else '>256'

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('source')
    ap.add_argument('out')
    ap.add_argument('--size', default='240x160')
    ap.add_argument('--dither', action='store_true', help='Floyd-Steinberg dither for pictures with more than 256 colors')
    a = ap.parse_args()
    size = tuple(int(v) for v in a.size.lower().split('x'))
    os.makedirs(a.out, exist_ok=True)
    files = [a.source] if os.path.isfile(a.source) else \
        [os.path.join(a.source, f) for f in sorted(os.listdir(a.source)) if f.lower().endswith(EXTS)]
    if not files:
        sys.exit('no pictures found')
    for f in files:
        dst = os.path.join(a.out, os.path.splitext(os.path.basename(f))[0] + '.bmp')
        sz, nc = convert(f, dst, size, a.dither)
        print('%s -> %s  %dx%d  colors: %s  %d bytes' % (os.path.basename(f), dst, sz[0], sz[1], nc, os.path.getsize(dst)))

main()
