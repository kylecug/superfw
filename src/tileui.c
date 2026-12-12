/*
 * Copyright (C) 2026 SuperFW contributors
 *
 * This program is free software: you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	 See the GNU
 * General Public License for more details.
 */

// Tile mode renderer of the menu: records draw commands, rasterizes the 8 line strips that changed.
// See tileui.h.

#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#include "gbahw.h"
#include "compiler.h"
#include "tileui.h"
#include "fonts/font_render.h"
#include "common.h"

#ifdef EMU_SD
// Test builds: scanline clock (V-blank starts a frame) and counters read by the emulator.
int tl_prof_lines(void) {
  return (int)(frame_count * 228 + (REG_VCOUNT + 68) % 228);
}
#define PROF_DBG ((volatile uint32_t*)0x09F00040)
#endif

// ---- VRAM layout (BG VRAM is 64KB) -------------------------------------------------------------
// Page:    charbase 0, tiles 0..599          0x0000..0x4AFF   (30x20 tiles, row major)
// List:    charbase 1, tiles 88..717         0x4B00..0x99BF   (TL_SLOTS strips of 30 tiles)
// Overlay: charbase 2, tiles 206..805        0x99C0..0xE4BF   (30x20 tiles, row major)
// Blank:   charbase 2, tile 806              0xE4C0..0xE4DF   (transparent, around the overlay)
// Maps:    screenblock 29 (list), 30 (page), 31 (overlay)
#define TL_STRIP_TILES  30
#define TL_STRIP_BYTES  (TL_STRIP_TILES * 32)
_Static_assert(TL_STRIP_BYTES == TL_STAGE_BYTES, "staging strip size");
#define TL_SLOTS        21

#define PAGE_TILES      ((volatile uint8_t*)0x06000000)
#define LIST_TILES      ((volatile uint8_t*)0x06004B00)
#define LIST_TILE0      88
#define OVL_TILES       ((volatile uint8_t*)0x060099C0)
#define OVL_TILE0       206
#define OVL_BLANK       806
#define BLANK_TILE      ((volatile uint8_t*)0x0600E4C0)
#define MAP_LIST        ((volatile uint16_t*)0x0600E800)
#define MAP_PAGE        ((volatile uint16_t*)0x0600F000)
#define MAP_OVL         ((volatile uint16_t*)0x0600F800)
#define MAPE(t)         ((uint16_t)((t) | (TL_PALBANK << 12)))

#define SCREEN_W        240
#define SCREEN_STRIPS   20

// ---- Commands ---------------------------------------------------------------------------------
enum { TC_RECT = 0, TC_ROUND, TC_RBOX, TC_TEXT, TC_GRAD };

typedef struct {
  uint8_t type, layer;
  uint8_t col, col2;        // Nibbles: color, RBOX fill (0xFF: none), ROUND: top_only
  int16_t x0, x1;           // RECT: [x0, x1); ROUND/RBOX: left, right; TEXT: x, column count
  int32_t y0, y1;           // Shape rows [y0, y1); TEXT: cell top, -
  int32_t ry0, ry1;         // Rows actually touched (shape rows clipped)
  uint16_t rowmask, skip;   // TEXT
  uint16_t maxcols;
  uint8_t cl, cr;           // ROUND/RBOX: horizontal clip [cl, cr) (cr 0: 256)
  uint8_t grp;              // Part of the sliding group (tl_xform())
  uint16_t stroff;          // TEXT: offset in the string arena
  int16_t coloff;           // TEXT: offset in the column arena (-1: not decoded yet)
  uint32_t hash;
} t_tcmd;

#define TL_NCMDS      160          // (the menu screens peak at about 60 commands and 1500 columns)
#define TL_STRBYTES   2048
#define TL_COLWORDS   3072

static t_tcmd cmds[TL_NCMDS] __attribute__((section(".ewram")));
static char strarena[TL_STRBYTES] __attribute__((section(".ewram")));
static uint16_t colarena[TL_COLWORDS] __attribute__((section(".ewram")));
static unsigned ncmds, strused, colused;
static unsigned curlayer = TL_PAGE;
static int xcl = 0, xcr = SCREEN_W;   // tl_xform(): clip of the next commands
static int grp_dx;                    // tl_xform(): the next commands slide (0: they don't)
static int grp_shift, grp_cl, grp_cr; // The sliding group of this frame: offset, clip and rows
static int grp_y0, grp_y1;

static uint8_t nibmap[256] __attribute__((section(".ewram")));          // Menu color (8 bit index) -> nibble

// What the VRAM holds: hash of the commands each strip was rasterized from.
static uint32_t page_hash[SCREEN_STRIPS] __attribute__((section(".ewram"))), ovl_hash[SCREEN_STRIPS] __attribute__((section(".ewram")));
static int32_t slot_vs[TL_SLOTS];    // List: virtual strip held by each slot (-1: none)
static uint32_t slot_hash[TL_SLOTS];
static int8_t maprow_slot[32];       // List: slot each map row points to
static int prev_lo = 0, prev_hi = -1;   // List: strips shown by the previous commit

// The strip being rasterized: 30 tiles of 8 rows of 8 nibbles (one word per tile row). It lives in
// a corner of the sprite VRAM that the tile mode does not use (IWRAM is short, VRAM is fast enough
// and has no problem with word accesses).
#define strip   ((uint32_t*)0x06013000)
#define STRIP_WORDS  (TL_STRIP_TILES * 8)

// The rasterized strips are kept aside and copied to the VRAM at the V-blank (tl_flush(), from the
// flip): copying them as they were drawn showed half updated windows and texts whenever a frame
// took longer than a frame to draw. They wait in the low SDRAM (tl_stage_mem, set by the menu: the
// EWRAM is full, and the high SDRAM is the SD card interface while the menu runs; the copy of a
// full staging area takes about 20 scanlines of the V-blank). When more strips change than fit (a
// new page: the old layers are hidden then) the rest go to the VRAM right away.
#define stage        ((volatile uint32_t (*)[STRIP_WORDS])tl_stage_mem)
volatile void *tl_stage_mem;
static volatile void *stage_dst[TL_STAGE] __attribute__((section(".ewram")));
static unsigned nstaged;
static uint16_t coltmp[SCREEN_W] __attribute__((section(".ewram")));

static const uint8_t round_inset[4] = { 3, 2, 1, 1 };

#define FNV_INIT  0x811C9DC5U
#define FNV_MUL   0x01000193U

static inline uint32_t mix(uint32_t h, uint32_t v) {
  return (h ^ v) * FNV_MUL;
}

void tl_colormap(unsigned color8, unsigned nibble) {
  nibmap[color8 & 0xFF] = nibble;
}

#ifdef EMU_SD
volatile unsigned tl_hw[3];   // High water marks (test builds)
#endif
void tl_begin(void) {
  #ifdef EMU_SD
  if (ncmds > tl_hw[0]) tl_hw[0] = ncmds;
  if (colused > tl_hw[1]) tl_hw[1] = colused;
  if (strused > tl_hw[2]) tl_hw[2] = strused;
  #endif
  ncmds = strused = colused = 0;
  xcl = 0; xcr = SCREEN_W; grp_dx = grp_shift = 0;
  grp_y0 = SCREEN_STRIPS * 8; grp_y1 = 0;
}

void tl_layer(unsigned layer) {
  curlayer = layer;
}

unsigned tl_cur_layer(void) {
  return curlayer;
}

void tl_xform(int dx, int cl, int cr) {
  grp_dx = dx;
  if (dx) {
    grp_shift = dx;
    grp_cl = cl < 0 ? 0 : cl;
    grp_cr = cr > SCREEN_W ? SCREEN_W : cr;
  }
  xcl = cl < 0 ? 0 : cl;
  xcr = cr > SCREEN_W ? SCREEN_W : cr;
}

bool tl_group(int *dx, int *cl, int *cr, int *y0, int *y1) {
  if (!grp_shift || grp_y1 <= grp_y0)
    return false;
  *dx = grp_shift; *cl = grp_cl; *cr = grp_cr;
  *y0 = grp_y0 < 0 ? 0 : grp_y0;
  *y1 = grp_y1 > SCREEN_STRIPS * 8 ? SCREEN_STRIPS * 8 : grp_y1;
  return true;
}

static t_tcmd *newcmd(unsigned type, int ry0, int ry1) {
  if (ncmds >= TL_NCMDS || ry1 <= ry0)
    return NULL;
  t_tcmd *c = &cmds[ncmds++];
  c->type = type;
  c->layer = curlayer;
  c->ry0 = ry0;
  c->ry1 = ry1;
  c->cl = xcl;
  c->cr = xcr;
  c->grp = grp_dx && curlayer == TL_OVL;
  if (c->grp) {
    if (ry0 < grp_y0) grp_y0 = ry0;
    if (ry1 > grp_y1) grp_y1 = ry1;
  }
  return c;
}

static uint32_t cmd_hash(const t_tcmd *c) {
  uint32_t h = FNV_INIT;
  h = mix(h, c->type | (c->col << 8) | (c->col2 << 16));
  h = mix(h, (uint16_t)c->x0 | ((uint32_t)(uint16_t)c->x1 << 16));
  h = mix(h, c->y0);
  h = mix(h, c->y1);
  h = mix(h, c->ry0);
  h = mix(h, c->ry1);
  h = mix(h, c->cl | (c->cr << 8));
  return h;
}

void tl_rect(int x0, int x1, int y0, int y1, unsigned color8) {
  if (x0 < xcl) x0 = xcl;
  if (x1 > xcr) x1 = xcr;
  if (x1 <= x0)
    return;
  t_tcmd *c = newcmd(TC_RECT, y0, y1);
  if (!c)
    return;
  c->col = nibmap[color8 & 0xFF];
  c->col2 = 0;
  c->x0 = x0; c->x1 = x1;
  c->y0 = y0; c->y1 = y1;
  c->hash = cmd_hash(c);
}

void tl_grad(int x0, int x1, int y0, int y1, unsigned nib0, unsigned shades) {
  if (x0 < xcl) x0 = xcl;
  if (x1 > xcr) x1 = xcr;
  if (x1 <= x0 || y1 <= y0 || !shades)
    return;
  t_tcmd *c = newcmd(TC_GRAD, y0, y1);
  if (!c)
    return;
  c->col = nib0;
  c->col2 = shades;
  c->x0 = x0; c->x1 = x1;
  c->y0 = y0; c->y1 = y1;
  c->hash = cmd_hash(c);
}

void tl_round(int x, int y, int w, int h, unsigned color8, bool top_only, int cy0, int cy1) {
  t_tcmd *c = newcmd(TC_ROUND, y > cy0 ? y : cy0, y + h < cy1 ? y + h : cy1);
  if (!c)
    return;
  c->col = nibmap[color8 & 0xFF];
  c->col2 = top_only;
  c->x0 = x; c->x1 = x + w;
  c->y0 = y; c->y1 = y + h;
  c->hash = cmd_hash(c);
}

void tl_rbox(int l, int r, int t, int b, unsigned outline8, int fill8, int cy0, int cy1) {
  t_tcmd *c = newcmd(TC_RBOX, t > cy0 ? t : cy0, b < cy1 ? b : cy1);
  if (!c)
    return;
  c->col = nibmap[outline8 & 0xFF];
  c->col2 = fill8 >= 0 ? nibmap[fill8 & 0xFF] : 0xFF;
  c->x0 = l; c->x1 = r;
  c->y0 = t; c->y1 = b;
  c->hash = cmd_hash(c);
}

// Copies a string (terminator included) and hashes it, in one pass. Returns the bytes copied, 0
// if it does not fit in max bytes.
ARM_CODE IWRAM_CODE NOINLINE
static unsigned copy_hash(char *dst, const char *src, unsigned max, uint32_t *hash) {
  uint32_t h = FNV_INIT;
  for (unsigned n = 0; n < max; n++) {
    const uint8_t ch = (uint8_t)src[n];
    dst[n] = ch;
    if (!ch) {
      *hash = h;
      return n + 1;
    }
    h = (h ^ ch) * 16777619U;
  }
  return 0;
}

void tl_text(const char *s, int x, int y, unsigned skip, unsigned maxcols, unsigned rowmask, unsigned color8) {
  rowmask &= 0xFFFF;
  if (!rowmask || !*s || x >= xcr)
    return;
  if (x < xcl) {
    skip += xcl - x;
    if (maxcols <= (unsigned)(xcl - x))
      return;
    maxcols -= xcl - x;
    x = xcl;
  }
  if (maxcols > (unsigned)(xcr - x))
    maxcols = xcr - x;

  int lo = 0, hi = 15;
  while (!(rowmask & (1U << lo))) lo++;
  while (!(rowmask & (1U << hi))) hi--;

  if (strused >= TL_STRBYTES)
    return;
  uint32_t sh;
  const unsigned len = copy_hash(&strarena[strused], s, TL_STRBYTES - strused, &sh);
  if (!len)
    return;
  t_tcmd *c = newcmd(TC_TEXT, y + lo, y + hi + 1);
  if (!c)
    return;
  c->stroff = strused;
  strused += len;
  c->col = nibmap[color8 & 0xFF];
  c->col2 = 0;
  c->x0 = x; c->x1 = 0;
  c->y0 = y; c->y1 = y + 16;
  c->rowmask = rowmask;
  c->skip = skip > 0xFFFF ? 0xFFFF : skip;
  c->maxcols = maxcols;
  c->coloff = -1;
  uint32_t h = cmd_hash(c);
  h = mix(h, rowmask | ((uint32_t)c->skip << 16));
  h = mix(h, maxcols);
  c->hash = mix(h, sh);
}

// ---- Rasterization -------------------------------------------------------------------------------
// Horizontal clip of the command being rasterized
static int span_l = 0, span_r = SCREEN_W;

// Fills the pixels [x0, x1) of strip row r.
ARM_CODE IWRAM_CODE NOINLINE
static void sb_span(unsigned r, int x0, int x1, uint32_t cw) {
  if (x0 < span_l) x0 = span_l;
  if (x1 > span_r) x1 = span_r;
  if (x1 <= x0)
    return;
  const int t0 = x0 >> 3, t1 = (x1 - 1) >> 3;
  uint32_t *p = &strip[t0 * 8 + r];
  const uint32_t m0 = 0xFFFFFFFFU << ((x0 & 7) * 4);
  const uint32_t m1 = 0xFFFFFFFFU >> ((7 - ((x1 - 1) & 7)) * 4);
  if (t0 == t1) {
    const uint32_t m = m0 & m1;
    *p = (*p & ~m) | (cw & m);
    return;
  }
  *p = (*p & ~m0) | (cw & m0);
  p += 8;
  for (int t = t0 + 1; t < t1; t++, p += 8)
    *p = cw;
  *p = (*p & ~m1) | (cw & m1);
}

// Text: the glyph columns (bit j = cell row j) for the strip rows [sy, sy + 8).
// Works a tile (8 pixels, one 32-bit word) at a time: gathers the 8 column bits, widens them to
// a nibble mask and writes the word once.
static const uint32_t nib_expand[16] = {
  0x0000, 0x000F, 0x00F0, 0x00FF, 0x0F00, 0x0F0F, 0x0FF0, 0x0FFF,
  0xF000, 0xF00F, 0xF0F0, 0xF0FF, 0xFF00, 0xFF0F, 0xFFF0, 0xFFFF };

ARM_CODE IWRAM_CODE NOINLINE
static void sb_text(const uint16_t *cols, unsigned n, int x, int celly, unsigned rowmask, int sy, unsigned nib) {
  const int sh = sy - celly;     // glyph row = strip row + sh
  unsigned rm = sh >= 0 ? rowmask >> sh : rowmask << -sh;
  rm &= 0xFF;
  if (!rm || !n)
    return;
  const uint32_t nw = nib * 0x11111111U;
  const int t0 = x >> 3, t1 = (x + (int)n - 1) >> 3;
  uint32_t *w = &strip[t0 * 8];
  for (int t = t0; t <= t1; t++, w += 8) {
    const int base = t * 8 - x;
    const uint16_t *c = &cols[base];
    uint32_t lo = 0, hi = 0;
    if (base >= 0 && base + 8 <= (int)n) {
      #define CB(k) ((sh >= 0 ? c[k] >> sh : c[k] << -sh) & rm)
      lo = CB(0) | CB(1) << 8 | CB(2) << 16 | CB(3) << 24;
      hi = CB(4) | CB(5) << 8 | CB(6) << 16 | CB(7) << 24;
      #undef CB
    } else {
      for (int k = 0; k < 8; k++) {
        if (base + k < 0 || base + k >= (int)n)
          continue;
        const uint32_t v = (sh >= 0 ? c[k] >> sh : c[k] << -sh) & rm;
        if (k < 4) lo |= v << (k * 8); else hi |= v << ((k - 4) * 8);
      }
    }
    if (!(lo | hi))
      continue;
    // 8x8 bit transpose: byte k = column k (bit r = row r)  ->  byte r = row r (bit k = column k).
    uint32_t q;
    q = (lo ^ (lo >> 7)) & 0x00AA00AA;  lo ^= q ^ (q << 7);
    q = (hi ^ (hi >> 7)) & 0x00AA00AA;  hi ^= q ^ (q << 7);
    q = (lo ^ (lo >> 14)) & 0x0000CCCC; lo ^= q ^ (q << 14);
    q = (hi ^ (hi >> 14)) & 0x0000CCCC; hi ^= q ^ (q << 14);
    q = (lo & 0x0F0F0F0F) | ((hi << 4) & 0xF0F0F0F0);
    hi = ((lo >> 4) & 0x0F0F0F0F) | (hi & 0xF0F0F0F0);
    lo = q;
    for (unsigned r = 0; r < 8; r++) {
      const unsigned bits = ((r < 4 ? lo : hi) >> ((r & 3) * 8)) & 0xFF;
      if (!bits)
        continue;
      const uint32_t m = nib_expand[bits & 15] | (nib_expand[bits >> 4] << 16);
      w[r] = (w[r] & ~m) | (nw & m);
    }
  }
}

static void raster_cmd(t_tcmd *c, int sy) {
  const int ra = c->ry0 > sy ? c->ry0 : sy;
  const int rb = c->ry1 < sy + 8 ? c->ry1 : sy + 8;
  const uint32_t cw = c->col * 0x11111111U;
  span_l = c->cl;
  span_r = c->cr ? c->cr : 256;

  switch (c->type) {
  case TC_RECT:
    for (int y = ra; y < rb; y++)
      sb_span(y - sy, c->x0, c->x1, cw);
    break;
  case TC_GRAD: {
    // Shades col .. col + col2 - 1 from top to bottom, the steps are dithered (ordered 4x4).
    static const uint8_t bayer4[4][4] = {
      { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    const int h = c->y1 - c->y0;
    const int steps = (c->col2 - 1) * 16;
    for (int y = ra; y < rb; y++) {
      const int pos = h > 1 ? (y - c->y0) * steps / (h - 1) : 0;
      const unsigned idx = pos >> 4, frac = pos & 15;
      uint32_t pat = 0;
      for (unsigned x = 0; x < 8; x++) {
        const unsigned n = c->col + idx + (bayer4[y & 3][x & 3] < frac ? 1 : 0);
        pat |= n << (x * 4);
      }
      sb_span(y - sy, c->x0, c->x1, pat);
    }
    break;
  }
  case TC_ROUND: {
    const int h = c->y1 - c->y0;
    for (int y = ra; y < rb; y++) {
      const int i = y - c->y0;
      const int d = c->col2 ? i : (i < h - 1 - i ? i : h - 1 - i);
      const int ins = d < 4 ? round_inset[d] : 0;
      sb_span(y - sy, c->x0 + ins, c->x1 - ins, cw);
    }
    break;
  }
  case TC_RBOX: {
    const int h = c->y1 - c->y0;
    const uint32_t fw = c->col2 * 0x11111111U;
    for (int y = ra; y < rb; y++) {
      const int i = y - c->y0;
      const int d = i < h - 1 - i ? i : h - 1 - i;
      const int ins = d < 4 ? round_inset[d] : 0;
      const int xa = c->x0 + ins, xb = c->x1 - ins;
      if (d < 2)
        sb_span(y - sy, xa, xb, cw);
      else {
        sb_span(y - sy, xa, xa + 2, cw);
        sb_span(y - sy, xb - 2, xb, cw);
        if (c->col2 != 0xFF)
          sb_span(y - sy, xa + 2, xb - 2, fw);
      }
    }
    break;
  }
  case TC_TEXT: {
    const uint16_t *cols;
    unsigned n;
    if (c->coloff >= 0) {
      cols = &colarena[c->coloff];
      n = c->x1;
    } else if (colused + c->maxcols <= TL_COLWORDS) {
      n = font_text_cols(&strarena[c->stroff], &colarena[colused], c->skip, c->maxcols);
      c->coloff = colused;
      c->x1 = n;
      cols = &colarena[colused];
      colused += n;
    } else {
      n = font_text_cols(&strarena[c->stroff], coltmp, c->skip, c->maxcols);
      cols = coltmp;
    }
    sb_text(cols, n, c->x0, c->y0, c->rowmask, sy, c->col);
    break;
  }
  }
}

// Rasterizes the rows [sy, sy + 8) of a layer and copies the strip to the VRAM.
void tl_flush(void) {
  for (unsigned i = 0; i < nstaged; i++)
    dma_memcpy32(stage_dst[i], (const void*)stage[i], STRIP_WORDS);
  nstaged = 0;
}

// Commands of each screen strip of the layer being committed (built by commit_screen())
#define TL_BUCKET  400
static uint8_t bucket[TL_BUCKET] __attribute__((section(".ewram")));
static uint16_t bucket_at[SCREEN_STRIPS + 1] __attribute__((section(".ewram")));
static bool bucket_ok;

static void raster_strip(unsigned layer, int sy, volatile void *dst) {
  #ifdef EMU_SD
  PROF_DBG[4]++;
  #endif
  const unsigned si = sy >> 3;
  const bool bk = bucket_ok && si < SCREEN_STRIPS;
  const unsigned kb = bk ? bucket_at[si] : 0, ke = bk ? bucket_at[si + 1] : ncmds;
  dma_memset16(strip, 0, STRIP_WORDS * 2);
  for (unsigned k = kb; k < ke; k++) {
    t_tcmd *c = &cmds[bk ? bucket[k] : k];
    if (c->layer == layer && c->ry0 < sy + 8 && c->ry1 > sy)
      raster_cmd(c, sy);
  }
  // (a strip rasterized twice before the flip: the newer one replaces the staged one)
  unsigned i = 0;
  while (i < nstaged && stage_dst[i] != dst)
    i++;
  if (i < TL_STAGE) {
    if (i == nstaged)
      stage_dst[nstaged++] = dst;
    dma_memcpy32(stage[i], strip, STRIP_WORDS);
  } else
    dma_memcpy32(dst, strip, STRIP_WORDS);
}

// Hashes of the strips [s0, s0 + n) of a layer (by the commands that touch them).
static void strip_hashes(unsigned layer, int s0, unsigned n, uint32_t *h) {
  for (unsigned i = 0; i < n; i++)
    h[i] = FNV_INIT;
  for (unsigned i = 0; i < ncmds; i++) {
    const t_tcmd *c = &cmds[i];
    if (c->layer != layer)
      continue;
    int a = (c->ry0 >> 3) - s0, b = ((c->ry1 - 1) >> 3) - s0;
    if (b < 0 || a >= (int)n)
      continue;
    if (a < 0) a = 0;
    if (b >= (int)n) b = n - 1;
    for (int s = a; s <= b; s++)
      h[s] = mix(h[s], c->hash);
  }
}

static void commit_screen(unsigned layer, uint32_t *stored, volatile uint8_t *tiles) {
  uint32_t h[SCREEN_STRIPS];
  strip_hashes(layer, 0, SCREEN_STRIPS, h);
  // Bucket the commands by strip (counting sort, the command order is kept)
  uint16_t cnt[SCREEN_STRIPS + 1];
  memset(cnt, 0, sizeof(cnt));
  for (unsigned k = 0; k < ncmds; k++) {
    const t_tcmd *c = &cmds[k];
    if (c->layer != layer || c->ry1 <= 0 || c->ry0 >= SCREEN_STRIPS * 8)
      continue;
    const int a = c->ry0 < 0 ? 0 : c->ry0 >> 3, b = MIN((c->ry1 - 1) >> 3, SCREEN_STRIPS - 1);
    for (int i = a; i <= b; i++)
      cnt[i + 1]++;
  }
  for (unsigned i = 0; i < SCREEN_STRIPS; i++)
    cnt[i + 1] += cnt[i];
  bucket_ok = cnt[SCREEN_STRIPS] <= TL_BUCKET;
  if (bucket_ok) {
    memcpy(bucket_at, cnt, sizeof(cnt));
    for (unsigned k = 0; k < ncmds; k++) {
      const t_tcmd *c = &cmds[k];
      if (c->layer != layer || c->ry1 <= 0 || c->ry0 >= SCREEN_STRIPS * 8)
        continue;
      const int a = c->ry0 < 0 ? 0 : c->ry0 >> 3, b = MIN((c->ry1 - 1) >> 3, SCREEN_STRIPS - 1);
      for (int i = a; i <= b; i++)
        bucket[cnt[i]++] = k;
    }
  }
  for (unsigned s = 0; s < SCREEN_STRIPS; s++) {
    if (h[s] != stored[s]) {
      raster_strip(layer, s * 8, &tiles[s * TL_STRIP_BYTES]);
      stored[s] = h[s];
    }
  }
  bucket_ok = false;
}

static void map_list_row(unsigned m, unsigned slot) {
  if (maprow_slot[m] == (int)slot)
    return;
  maprow_slot[m] = slot;
  volatile uint16_t *row = &MAP_LIST[m * 32];
  const unsigned t0 = LIST_TILE0 + slot * TL_STRIP_TILES;
  for (unsigned c = 0; c < TL_STRIP_TILES; c++)
    row[c] = MAPE(t0 + c);
}

static void commit_list(int list_sp, int list_y0, int list_y1) {
  if (list_y1 <= list_y0)
    return;
  const int lo = (list_y0 + list_sp) >> 3;
  const int hi = (list_y1 - 1 + list_sp) >> 3;
  const unsigned n = hi - lo + 1;
  uint32_t h[32];
  if (n > TL_SLOTS)
    return;      // (never: the viewport is shorter than the ring)
  strip_hashes(TL_LIST, lo, n, h);

  for (unsigned k = 0; k < n; k++) {
    const int vs = lo + (int)k;
    int slot = -1;
    for (unsigned i = 0; i < TL_SLOTS; i++)
      if (slot_vs[i] == vs) {
        slot = i;
        break;
      }
    if (slot < 0) {
      // A free slot, or one that neither this frame nor the one on screen shows.
      int fallback = -1;
      for (unsigned i = 0; i < TL_SLOTS; i++) {
        const int v = slot_vs[i];
        if (v >= lo && v <= hi)
          continue;
        if (v < 0 || v < prev_lo || v > prev_hi) {
          slot = i;
          break;
        }
        if (fallback < 0)
          fallback = i;
      }
      if (slot < 0)
        slot = fallback;
      slot_vs[slot] = vs;
      slot_hash[slot] = ~h[k];        // (forces the rasterization)
    }
    map_list_row(vs & 31, slot);
    if (slot_hash[slot] != h[k]) {
      raster_strip(TL_LIST, vs * 8, &LIST_TILES[slot * TL_STRIP_BYTES]);
      slot_hash[slot] = h[k];
    }
  }
  prev_lo = lo;
  prev_hi = hi;
}


void tl_commit(int list_sp, int list_y0, int list_y1) {
  #ifdef EMU_SD
  const int t0 = tl_prof_lines();
  #endif
  commit_screen(TL_PAGE, page_hash, PAGE_TILES);
  commit_list(list_sp, list_y0, list_y1);
  commit_screen(TL_OVL, ovl_hash, OVL_TILES);
  #ifdef EMU_SD
  PROF_DBG[3] += tl_prof_lines() - t0;
  #endif
}

void tl_reset_vram(void) {
  nstaged = 0;
  // Maps: page and overlay are a 30x20 row major tile sheet, the rest of the overlay is blank.
  for (unsigned r = 0; r < 32; r++)
    for (unsigned c = 0; c < 32; c++) {
      const bool in = r < SCREEN_STRIPS && c < TL_STRIP_TILES;
      MAP_PAGE[r * 32 + c] = MAPE(in ? r * TL_STRIP_TILES + c : 0);
      MAP_OVL[r * 32 + c] = MAPE(in ? OVL_TILE0 + r * TL_STRIP_TILES + c : OVL_BLANK);
      MAP_LIST[r * 32 + c] = MAPE(LIST_TILE0);
    }
  dma_memset16(BLANK_TILE, 0, 16);
  for (unsigned i = 0; i < 32; i++)
    maprow_slot[i] = -1;
  for (unsigned i = 0; i < TL_SLOTS; i++) {
    slot_vs[i] = -1;
    slot_hash[i] = 0;
  }
  // (0 is never the hash of a strip: everything gets rasterized on the next commit)
  memset(page_hash, 0, sizeof(page_hash));
  memset(ovl_hash, 0, sizeof(ovl_hash));
  prev_lo = 0;
  prev_hi = -1;
}
