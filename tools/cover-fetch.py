#!/usr/bin/env python3
#
# Finds GBA ROMs without a cover on an SD card (or any folder), downloads a box art for them
# from the libretro thumbnails server and converts it to the cover format SuperFW reads
# (see cover-convert.py). Covers that already exist are never touched, and covers of games
# that are not on the card are left alone.
#
# The game is identified by the game code in the ROM header: libretro's serial database maps the
# code to the official name, and the box art is named after it. ROMs that are patched/translated
# versions keep the code of the original game, so they find the original cover. When the exact
# code is not in the database (translations sometimes change the region letter) the same game
# in other regions is tried.
#
# Usage: cover-fetch.py <sd root> [--art <art dir, default <sd root>/.superfw/art>] [--cache dir]
# Needs Pillow.

import argparse, importlib.util, io, os, re, sys, time, urllib.parse, urllib.request
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("coverconv", os.path.join(HERE, "cover-convert.py"))
conv = importlib.util.module_from_spec(spec)
spec.loader.exec_module(conv)

DAT_URL = "https://raw.githubusercontent.com/libretro/libretro-database/master/metadat/serial/Nintendo%20-%20Game%20Boy%20Advance.dat"
ART_URL = "https://raw.githubusercontent.com/libretro-thumbnails/Nintendo_-_Game_Boy_Advance/master/Named_Boxarts/"
TREE_URL = "https://api.github.com/repos/libretro-thumbnails/Nintendo_-_Game_Boy_Advance/git/trees/master?recursive=1"
UA = {"User-Agent": "superfw-cover-fetch/1.0"}

def get(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read()

def load_names(cache):
    path = os.path.join(cache, "gba-serial.dat")
    if not os.path.exists(path):
        os.makedirs(cache, exist_ok=True)
        open(path, "wb").write(get(DAT_URL))
    names = {}
    comment = None
    for line in open(path, encoding="utf-8", errors="replace"):
        m = re.match(r'\s*comment "(.*)"', line)
        if m:
            comment = m.group(1)
        m = re.match(r'\s*serial "AGB-(\w{4})-\w+"', line)
        if m and comment:
            names.setdefault(m.group(1), [])
            if comment not in names[m.group(1)]:
                names[m.group(1)].append(comment)
    return names

def load_boxarts(cache):
    """Names (without .png) of the box arts that exist on the server."""
    import json
    path = os.path.join(cache, "gba-boxarts.txt")
    if not os.path.exists(path):
        tree = json.loads(get(TREE_URL))["tree"]
        lst = [t["path"][len("Named_Boxarts/"):-4] for t in tree
               if t["path"].startswith("Named_Boxarts/") and t["path"].endswith(".png")]
        os.makedirs(cache, exist_ok=True)
        open(path, "w", encoding="utf-8").write(chr(10).join(lst))
    return set(open(path, encoding="utf-8").read().split(chr(10)))

def base_title(n):
    return re.sub(r"\s*\(.*", "", n).strip().lower()

def find_art(name, boxarts, by_title):
    """The file name of the box art of a game name, or None."""
    n = name.replace("&", "_")
    if n in boxarts:
        return n
    # Same game, other revision/language tags: prefer USA/Europe, then whatever there is
    alt = by_title.get(base_title(name), [])
    for pref in ("(USA", "(Europe", "(World", "(Japan"):
        for a in alt:
            if pref in a:
                return a
    return alt[0] if alt else None

def candidates(code, names):
    """Names to try for a game code: the exact code first, then the same game in other regions."""
    tried = [code]
    order = "JEPXDFSIKUYZ" if code[3] in "JC" else "EPJXDFSIKUYZ"
    tried += [code[:3] + r for r in order if code[:3] + r != code]
    out = []
    for c in tried:
        for n in names.get(c, []):
            if n not in out:
                out.append(n)
        if out and c == code:
            break          # exact code known: do not guess
    return out

def box_to_img(png, size=64, colors=64):
    im = Image.open(io.BytesIO(png)).convert("RGB")
    s = size / max(im.width, im.height)
    w, h = max(2, round(im.width * s)), max(2, round(im.height * s))
    im = im.resize((w, h), Image.LANCZOS)
    # (the firmware centers pictures that are smaller than 64x64)
    w &= ~1
    im = im.crop((0, 0, w, h))
    q = im.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG)
    pal = q.getpalette()[: colors * 3]
    pix = list(q.getdata())
    n = min(len(pal) // 3, max(pix) + 1)
    import struct
    out = bytearray(b"SFWA") + struct.pack("<HHHH", w, h, n, 0)
    for i in range(n):
        r, g, b = pal[i * 3: i * 3 + 3]
        out += struct.pack("<H", (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10))
    return bytes(out + bytes(pix))

def scan_roms(root):
    codes = {}
    for r, _, files in os.walk(root):
        if ".superfw" in r or "System Volume" in r:
            continue
        for f in files:
            if f.lower().endswith((".gba", ".agb")):
                try:
                    h = open(os.path.join(r, f), "rb").read(0xC0)
                except OSError:
                    continue
                c = h[0xAC:0xB0].decode("latin1")
                if len(h) == 0xC0 and re.fullmatch(r"[A-Z0-9]{4}", c):
                    codes.setdefault(c, []).append(os.path.join(r, f))
    return codes

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root")
    ap.add_argument("--art", help="where the new covers are written (default: <root>/.superfw/art)")
    ap.add_argument("--cache", default=os.path.join(HERE, "..", ".cover-cache"))
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    art = a.art or os.path.join(a.root, ".superfw", "art")

    names = load_names(a.cache)
    boxarts = load_boxarts(a.cache)
    by_title = {}
    for b in sorted(boxarts):
        by_title.setdefault(base_title(b), []).append(b)
    existing = os.path.join(a.root, ".superfw", "art")
    codes = scan_roms(a.root)
    todo = [c for c in sorted(codes)
            if not os.path.exists(os.path.join(art, c[0], c[1], c + ".img"))
            and not os.path.exists(os.path.join(existing, c[0], c[1], c + ".img"))]
    print("%d ROMs, %d game codes, %d without a cover" % (sum(map(len, codes.values())), len(codes), len(todo)))

    found, missing = 0, []
    for c in todo:
        got = None
        for n in candidates(c, names):
            fn = find_art(n, boxarts, by_title)
            if not fn:
                continue
            try:
                png = get(ART_URL + urllib.parse.quote(fn + ".png"))
            except Exception:
                continue
            got = (fn, png)
            break
        if not got:
            missing.append(c)
            print("  %s: no cover found (%s)" % (c, os.path.basename(codes[c][0])))
            continue
        print("  %s: %s" % (c, got[0]))
        found += 1
        if not a.dry_run:
            d = os.path.join(art, c[0], c[1])
            os.makedirs(d, exist_ok=True)
            open(os.path.join(d, c + ".img"), "wb").write(box_to_img(got[1]))
        time.sleep(0.2)
    print("added %d covers, %d games without one" % (found, len(missing)))

if __name__ == "__main__":
    main()
