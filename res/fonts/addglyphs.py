#!/usr/bin/env python3
#
# Appends fixed width (12 or 10 pixel) glyph blocks to an existing font pack, taking the glyphs
# from Fusion Pixel monospaced BDF files. The blocks (and glyphs) already in the pack are kept
# byte for byte: new blocks go at the end of the block index, their glyphs at the end of the data
# (block offsets are relative to the start of the data, so the old ones do not change).
# Ranges that overlap a block of the pack are skipped (running it twice changes nothing).
#
# Used to add the punctuation and symbols common in Chinese texts (quotes, ellipsis, 「」【】,
# full-width letters, ～, arrows, circled numbers, box drawing, ★, ♀♂...) to the packs:
#
#   ./addglyphs.py --pack ../fonts-ext.pack --size 12 --bdf fusion-pixel-12px-monospaced-zh_hans.bdf \
#       fusion-pixel-12px-monospaced-zh_hant.bdf fusion-pixel-12px-monospaced-ja.bdf
#   ./addglyphs.py --pack ../fonts-ext-10px.pack --size 10 --bdf (the 10px BDF files)
#
# (Fusion Pixel Font, SIL OFL 1.1: https://github.com/TakWolf/fusion-pixel-font)

import argparse, struct, sys

RANGES = [
  (0x2010, 0x2027),   # Dashes, quotes, bullet, ellipsis
  (0x2030, 0x203B),   # Per mille, primes, reference mark
  (0x2160, 0x216B),   # Roman numerals
  (0x2190, 0x2199),   # Arrows
  (0x2460, 0x249B),   # Circled and parenthesized numbers
  (0x2500, 0x254B),   # Box drawing
  (0x25A0, 0x25B7),   # Geometric shapes (25B8 is in the packs already, 8 pixels wide)
  (0x25B9, 0x25CF),
  (0x2605, 0x2606),   # Stars
  (0x2640, 0x2642),   # Female, male
  (0x2660, 0x266F),   # Card suits, notes
  (0x300A, 0x303F),   # The rest of the CJK punctuation (3000-3009 is there already)
  (0xFF21, 0xFF5E),   # Full-width letters, ～ (FF01-FF20 is there already)
  (0xFFE0, 0xFFE5),   # Full-width signs
]

FLAGS = {12: 0x2, 10: 0x4}
BOX = {12: [0x3FFC] + [0x2004] * 10 + [0x3FFC], 10: [0x1FF8] + [0x1008] * 8 + [0x1FF8]}

def parse_bdf(path):
  glyphs, cur, inbm, ascent, descent = {}, None, False, 10, 2
  for line in open(path, encoding='utf-8'):
    t = line.split()
    if not t:
      continue
    if t[0] == 'FONT_ASCENT':
      ascent = int(t[1])
    elif t[0] == 'FONT_DESCENT':
      descent = int(t[1])
    elif t[0] == 'STARTCHAR':
      cur, inbm = {'bm': []}, False
    elif cur is None:
      continue
    elif t[0] == 'ENCODING':
      cur['enc'] = int(t[1])
    elif t[0] == 'BBX':
      cur['bbx'] = tuple(int(x) for x in t[1:5])
    elif t[0] == 'BITMAP':
      inbm = True
    elif t[0] == 'ENDCHAR':
      glyphs[cur['enc']] = cur
      cur, inbm = None, False
    elif inbm:
      cur['bm'].append(t[0])
  return glyphs, ascent, (16 - (ascent + descent)) // 2

# Same placement as fusion2hex.py: 16 rows of cellw bits (leftmost pixel in the MSB), or None.
def cell_rows(g, ascent, pad, cellw):
  w, h, xo, yo = g['bbx']
  if xo < 0 or xo + w > cellw:
    return None
  top = pad + ascent - (yo + h)
  if top < 0 or top + h > 16:
    return None
  rows = [0] * 16
  for r, hexrow in enumerate(g['bm']):
    nbits = len(hexrow) * 4
    val = int(hexrow, 16)
    for c in range(w):
      if val & (1 << (nbits - 1 - c)):
        rows[top + r] |= 1 << (cellw - 1 - (xo + c))
  return rows

def glyph_cols(fonts, cp, size):
  for gl, asc, pad in fonts:
    if cp in gl:
      rows = cell_rows(gl[cp], asc, pad, size)
      if rows is not None:
        return [sum(1 << r for r in range(16) if rows[r] & (1 << (size - 1 - c))) for c in range(size)]
  return None

def main():
  ap = argparse.ArgumentParser()
  ap.add_argument('--pack', required=True)
  ap.add_argument('--size', type=int, required=True, choices=(10, 12))
  ap.add_argument('--bdf', nargs='+', required=True)
  a = ap.parse_args()

  d = open(a.pack, 'rb').read()
  assert d[:2] == b'FO', 'not a font pack'
  nblk, size = d[3], struct.unpack_from('<I', d, 4)[0]
  assert size == len(d)
  blocks = [struct.unpack_from('<IIII', d, 8 + 16 * i) for i in range(nblk)]
  data = d[8 + 16 * nblk:]
  fonts = [parse_bdf(p) for p in a.bdf]

  # The new glyphs must sit like the ones in the pack: compare a few existing ones
  same = total = 0
  for blk in blocks:
    if blk[2] == FLAGS[a.size]:
      for cp in range(blk[0], min(blk[1], blk[0] + 8) + 1):
        cols = glyph_cols(fonts, cp, a.size)
        if cols is None:
          continue
        off = blk[3] + (cp - blk[0]) * a.size * 2
        total += 1
        same += list(struct.unpack_from('<%dH' % a.size, data, off)) == cols
  print('placement check: %d of %d sample glyphs identical to the pack' % (same, total))

  newblk, newdata = [], b''
  for lo, hi in RANGES:
    if any(lo <= b[1] and hi >= b[0] for b in blocks):
      print('  %04X-%04X: already in the pack, skipped' % (lo, hi))
      continue
    glyphs, missing = b'', 0
    for cp in range(lo, hi + 1):
      cols = glyph_cols(fonts, cp, a.size)
      if cols is None:
        missing += 1
        cols = BOX[a.size]
      glyphs += struct.pack('<%dH' % a.size, *cols)
    newblk.append((lo, hi, FLAGS[a.size], len(data) + len(newdata)))
    newdata += glyphs + b'\0' * (-len(glyphs) % 4)
    print('  %04X-%04X: %d glyphs, %d missing (hollow box)' % (lo, hi, hi - lo + 1, missing))

  if not newblk:
    print('nothing to add')
    return
  allblk = blocks + newblk
  assert len(allblk) < 256
  body = data + newdata
  out = bytearray(b'FO' + bytes([d[2], len(allblk)]) + struct.pack('<I', 0))
  for b in allblk:
    out += struct.pack('<IIII', *b)
  out += body
  out += b'\0' * (-len(out) % 4)
  struct.pack_into('<I', out, 4, len(out))
  open(a.pack, 'wb').write(out)
  print('%s: %d -> %d bytes, %d blocks' % (a.pack, len(d), len(out), len(allblk)))

if __name__ == '__main__':
  main()
