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
# Wide box arts are cropped to a square (see fill_square), and upright box arts are preferred: a
# Japanese game gets the USA/European box when there is one.
#
# With --refresh the games that already have a cover get a new one too (to redo old covers with the
# current conversion); a cover is only replaced when the download works. Downloaded box arts are
# kept in the cache, so running it again does not download them again.
#
# Usage: cover-fetch.py <sd root> [--art <art dir, default <sd root>/.superfw/art>] [--cache dir] [--refresh]
# Needs Pillow.

import argparse, importlib.util, io, os, re, sys, time, urllib.parse, urllib.request
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("coverconv", os.path.join(HERE, "cover-convert.py"))
conv = importlib.util.module_from_spec(spec)
spec.loader.exec_module(conv)

DAT_URL = "https://raw.githubusercontent.com/libretro/libretro-database/master/metadat/serial/Nintendo%20-%20Game%20Boy%20Advance.dat"
NOINTRO_URL = "https://raw.githubusercontent.com/libretro/libretro-database/master/metadat/no-intro/Nintendo%20-%20Game%20Boy%20Advance.dat"
ART_URL = "https://raw.githubusercontent.com/libretro-thumbnails/Nintendo_-_Game_Boy_Advance/master/Named_Boxarts/"
TREE_URL = "https://api.github.com/repos/libretro-thumbnails/Nintendo_-_Game_Boy_Advance/git/trees/master?recursive=1"
UA = {"User-Agent": "superfw-cover-fetch/1.0"}

def get(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read()

def load_names(cache):
    """Game code -> game names. Two libretro databases: the serial one, and the No-Intro one
    (it knows many more codes, like the USA codes of games that the serial one only has in Japanese)."""
    names = {}
    for fname, url in (("gba-serial.dat", DAT_URL), ("gba-nointro.dat", NOINTRO_URL)):
        path = os.path.join(cache, fname)
        if not os.path.exists(path) or os.path.getsize(path) < 1000:
            os.makedirs(cache, exist_ok=True)
            open(path, "wb").write(get(url))
        title = None
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.match(r'\s*(?:comment|name) "(.*)"', line)     # (not the "rom ( name ..." lines)
            if m:
                title = m.group(1)
            # AGB-BPEE-USA, AGB-P-AWAJ (serial database), AWAE (No-Intro)
            m = re.match(r'\s*serial "(?:AGB-(?:P-)?)?(\w{4})(?:-\w+)?"', line)
            if m and title:
                names.setdefault(m.group(1), [])
                if title not in names[m.group(1)]:
                    names[m.group(1)].append(title)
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

def squash(n):
    """Lower case letters and digits only: the database and the box art names do not always write
    the same title the same way ("Rock n' Roll" / "Rock 'N Roll", "Bomber Man" / "Bomberman", "&" / "_")."""
    return re.sub(r"[^a-z0-9]", "", n.lower())

def base_title(n):
    return squash(re.sub(r"\s*\(.*", "", n))

def find_art(name, boxarts, by_title):
    """The file name of the box art of a game name, or None."""
    n = name.replace("&", "_")
    if n in boxarts:
        return n
    # Same game, other revision/language tags: prefer USA/Europe, then whatever there is
    bt = base_title(name)
    alt = by_title.get(bt, [])
    for a in alt:
        if squash(a) == squash(name):
            return a
    if not alt and len(bt) >= 10:
        # The box art title is longer or shorter ("Wario Land Advance" / "Wario Land Advance -
        # Youki no Otakara"): take the closest title that starts like this one.
        near = [t for t in by_title if t.startswith(bt) or bt.startswith(t) and len(t) >= 10]
        if near:
            near.sort(key=lambda t: abs(len(t) - len(bt)))
            alt = by_title[near[0]]
            region = re.search(r"\((USA|Europe|Japan|World)", name)
            for a in alt:
                if region and "(" + region.group(1) in a:
                    return a
    for pref in ("(USA", "(Europe", "(World", "(Japan"):
        for a in alt:
            if pref in a:
                return a
    return alt[0] if alt else None

def candidates(code, names):
    """Names to try for a game code: every region of the game (the first 3 letters of the code are
    the game, the last one the region). The ones whose box art is upright go first: USA, World,
    Europe; then the region of the code, then Japan (Japanese boxes are landscape)."""
    tags = {"E": "(USA", "J": "(Japan", "P": "(Europe", "D": "(Germany", "F": "(France", "S": "(Spain",
            "I": "(Italy", "C": "(China", "K": "(Korea"}
    pref = ["(USA", "(World", "(Europe", tags.get(code[3], "(USA"), "(Japan"]
    extra = ("(Virtual Console)", "(Beta", "(Proto", "(Demo", "(Sample", "(Alternate)")   # (last in each region)
    rank = lambda n: (next((i for i, t in enumerate(pref) if t in n), len(pref)), any(t in n for t in extra))
    out = []
    for r in code[3] + "EPJXDFSIKUYZC":
        for n in names.get(code[:3] + r, []):
            if n not in out:
                out.append(n)
    return sorted(out, key=rank)

def load_overrides():
    """cover-names.txt: box art names for the codes the database does not know (or gets wrong)."""
    out = {}
    path = os.path.join(HERE, "cover-names.txt")
    if os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            line = line.split("#")[0].rstrip()
            if "\t" in line:
                c, n = line.split("\t", 1)
                out.setdefault(c.strip(), []).append(n.strip())
    return out

def is_landscape(png):
    w, h = Image.open(io.BytesIO(png)).size
    return w > h * 1.15

def fill_square(im):
    """Crops a wide box art to a square, so it fills the cover box (no empty band above/below).
    USA/European boxes (a bit wider than high) lose part of the "GAME BOY ADVANCE" band on their
    left; Japanese boxes (landscape, about 1.6) are cropped around the middle."""
    w, h = im.size
    if w <= h:
        return im
    x = w - h if w <= h * 1.25 else (w - h) // 2
    return im.crop((x, 0, x + h, h))

def box_to_img(png, size=72, colors=64):
    im = fill_square(Image.open(io.BytesIO(png)).convert("RGB"))
    s = size / max(im.width, im.height)
    w, h = max(2, round(im.width * s)), max(2, round(im.height * s))
    # (the firmware centers pictures that are smaller than the cover box)
    return conv.encode(im.resize((w, h), Image.LANCZOS), colors)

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
    ap.add_argument("--refresh", action="store_true", help="also redo the covers that exist already")
    a = ap.parse_args()
    art = a.art or os.path.join(a.root, ".superfw", "art")

    names = load_names(a.cache)
    overrides = load_overrides()
    boxarts = load_boxarts(a.cache)
    by_title = {}
    for b in sorted(boxarts):
        by_title.setdefault(base_title(b), []).append(b)
    existing = os.path.join(a.root, ".superfw", "art")
    codes = scan_roms(a.root)
    todo = [c for c in sorted(codes)
            if a.refresh or not os.path.exists(os.path.join(art, c[0], c[1], c + ".img"))
            and not os.path.exists(os.path.join(existing, c[0], c[1], c + ".img"))]
    print("%d ROMs, %d game codes, %d %s" % (sum(map(len, codes.values())), len(codes), len(todo),
                                             "to do" if a.refresh else "without a cover"))
    pngdir = os.path.join(a.cache, "boxarts")
    os.makedirs(pngdir, exist_ok=True)

    found, missing = 0, []
    for c in todo:
        got = wide = None
        tried = set()
        for n in overrides.get(c, []) + candidates(c, names):
            url = n if n.startswith(("http://", "https://")) else None     # (a picture from elsewhere)
            fn = n if url or n in boxarts else find_art(n, boxarts, by_title)
            if not fn or fn in tried:
                continue
            tried.add(fn)
            cp = os.path.join(pngdir, re.sub(r'[<>:"/\|?*]', "_", fn) + ".png")
            if os.path.exists(cp):
                png = open(cp, "rb").read()
            else:
                try:
                    png = get(url or ART_URL + urllib.parse.quote(fn + ".png"))
                except Exception:
                    continue
                open(cp, "wb").write(png)
                time.sleep(0.2)
            if is_landscape(png):          # (Japanese box) keep looking for an upright one
                wide = wide or (fn, png)
                continue
            got = (fn, png)
            break
        got = got or wide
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
    print("%s %d covers, %d games without one%s" % ("wrote" if a.refresh else "added", found, len(missing),
                                                   " (their old cover, if any, stays)" if a.refresh else ""))

if __name__ == "__main__":
    main()
