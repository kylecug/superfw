/*
 * Copyright (C) 2024 David Guillen Fandos <david@davidgf.net>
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
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see
 * <http://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#include "compiler.h"
#include "utf_util.h"
#include "font_embed.h"
#include "hangul.h"

extern void *font_base_addr;

uint16_t font_row_mask = 0xFFFF;

// Memory structures that describe character/font data.

#define FLAG_FW16     0x00000001
#define FLAG_FW12     0x00000002
#define FLAG_FW10     0x00000004
#define FLAG_COMP     0x80000000

typedef struct {
  uint32_t start_char;   // First unicode char represented in this block
  uint32_t end_char;     // Last unicode char represented in this block
  uint32_t flags;        // Flags
  uint32_t block_off;    // Byte offset to the actual block data
} t_charblock_info;

typedef struct {
  char magic[2];                    // Set to "FO" in ASCII
  uint8_t version;                  // Usually v1
  uint8_t block_count;              // Number of charblks
  uint32_t data_size;               // Total size (with padding)
  t_charblock_info charblks[];
} t_charblock_header;

typedef struct {
  unsigned char_width;         // Width of the glyph
  unsigned spacing_cols;       // Number of spacing columns required after.
  unsigned nchars;             // Number of glyphs to overimpose.
  const uint16_t *data[3];     // Actual rendering data (column data).
} t_char_render_info;

#define MISSING_CHAR    26   // "?" char, should find a better one though
#define CHAR_SPACING     1

// Last blocks that matched. Consecutive characters nearly always fall in the same block, and
// walking the block tables means reading slow SDRAM, so we keep a couple of them in RAM.
// A zeroed entry (chptr == NULL) is invalid, so no initialization is needed.
typedef struct {
  uint32_t start_char, end_char, flags;
  const uint16_t *chptr;       // Start of the block data
} t_blkcache;

static t_blkcache blkcache[2];

#ifndef NO_SUPERCARD_INIT
// Advance (glyph width plus spacing) of recently measured characters. Measuring text (to fit or
// truncate it) is done for every row the menu draws, every frame, and decoding the advance reads
// slow SDRAM. Direct mapped, an entry holds code + 1 (0 is empty).
#define WCACHE_SIZE 256
static uint32_t wcache_code[WCACHE_SIZE] __attribute__((section(".ewram")));
static uint8_t wcache_adv[WCACHE_SIZE] __attribute__((section(".ewram")));
#endif

// Must be called whenever the font data in memory is replaced.
void font_cache_flush(void) {
  blkcache[0].chptr = NULL;
  blkcache[1].chptr = NULL;
  #ifndef NO_SUPERCARD_INIT
  memset(wcache_code, 0, sizeof(wcache_code));
  #endif
}

// Fills the render info for a character that belongs to the (cached) block.
static void fill_chinfo(const t_blkcache *blk, uint32_t code, t_char_render_info *chinfo) {
  const uint32_t code_offset = code - blk->start_char;
  const uint16_t *chptr = blk->chptr;

  if (blk->flags & FLAG_COMP) {
    unsigned glyphs[3];
    chinfo->char_width = 16;
    chinfo->spacing_cols = 0;
    chinfo->nchars = hangul_glyphs(code_offset, &glyphs[0], &glyphs[1], &glyphs[2]);
    for (unsigned j = 0; j < chinfo->nchars; j++)
      chinfo->data[j] = &chptr[16 * glyphs[j]];
  } else if (blk->flags & FLAG_FW16) {
    chinfo->char_width = 16;
    chinfo->spacing_cols = 0;   // No spacing for fixed width chars.
    chinfo->nchars = 1;
    chinfo->data[0] = &chptr[16 * code_offset];
  } else if (blk->flags & FLAG_FW12) {
    chinfo->char_width = 12;
    chinfo->spacing_cols = 0;   // The glyphs already include their own spacing.
    chinfo->nchars = 1;
    chinfo->data[0] = &chptr[12 * code_offset];
  } else if (blk->flags & FLAG_FW10) {
    chinfo->char_width = 10;
    chinfo->spacing_cols = 0;   // The glyphs already include their own spacing.
    chinfo->nchars = 1;
    chinfo->data[0] = &chptr[10 * code_offset];
  } else {
    // Lookup the second index (contains widths and offsets)
    uint16_t ientry = chptr[code_offset];
    const uint16_t *chdata = &chptr[blk->end_char - blk->start_char + 1];

    chinfo->char_width = (ientry >> 13) + 1;
    chinfo->spacing_cols = CHAR_SPACING;
    chinfo->nchars = 1;
    chinfo->data[0] = &chdata[ientry & 0x1FFF];
  }
}

// Looks up block info for a character code.
static bool lookup_chptr(uint32_t code, t_char_render_info *chinfo) {
  for (unsigned k = 0; k < 2; k++) {
    const t_blkcache *blk = &blkcache[k];
    if (blk->chptr && code >= blk->start_char && code <= blk->end_char) {
      fill_chinfo(blk, code, chinfo);
      return true;
    }
  }

  // Add here any font database pointers as you wish, they are looked up in order.
  // The font pack goes first: it has the glyphs (ASCII included) for the selected size.
  const void *font_dblist[] = {
    font_base_addr,
    font_ascii_embedded,
  };

  for (unsigned j = 0; j < sizeof(font_dblist)/sizeof(font_dblist[0]); j++) {
    const t_charblock_header *chdat = (const t_charblock_header*)(font_dblist[j]);

    // Points to the data area (after all the indices)
    const uint8_t *baseptr = (uint8_t*)&chdat->charblks[chdat->block_count];

    for (unsigned i = 0; i < chdat->block_count; i++) {
      if (code >= chdat->charblks[i].start_char &&
          code <= chdat->charblks[i].end_char) {
        t_blkcache nb = {
          chdat->charblks[i].start_char,
          chdat->charblks[i].end_char,
          chdat->charblks[i].flags,
          (const uint16_t*)&baseptr[chdat->charblks[i].block_off],
        };
        blkcache[1] = blkcache[0];
        blkcache[0] = nb;
        fill_chinfo(&nb, code, chinfo);
        return true;
      }
    }
  }
  return false;
}

// Width in pixels a character takes (spacing included).
static unsigned char_advance(uint32_t code) {
  #ifndef NO_SUPERCARD_INIT
  const unsigned slot = code & (WCACHE_SIZE - 1);
  if (wcache_code[slot] == code + 1)
    return wcache_adv[slot];
  #endif
  t_char_render_info chinfo;
  if (!lookup_chptr(code, &chinfo))
    lookup_chptr(MISSING_CHAR, &chinfo);
  const unsigned adv = chinfo.char_width + chinfo.spacing_cols;
  #ifndef NO_SUPERCARD_INIT
  wcache_code[slot] = code + 1;
  wcache_adv[slot] = adv;
  #endif
  return adv;
}

unsigned font_block_size() {
  const t_charblock_header *chdat = (const t_charblock_header*)(font_base_addr);
  return chdat->data_size;
}

unsigned font_width(const char *s) {
  unsigned pxcnt = 0;
  while (*s) {
    pxcnt += char_advance(utf8_decode(s));

    s += utf8_chlen(s);
  }
  return pxcnt;
}

unsigned font_width_lcap(const char *s, unsigned max_width) {
  int pxcnt = font_width(s);
  unsigned bcnt = 0;
  while (s[bcnt]) {
    if (pxcnt <= (signed)max_width)
      break;

    unsigned chwidth = char_advance(utf8_decode(&s[bcnt]));
    pxcnt -= chwidth;
    bcnt += utf8_chlen(&s[bcnt]);
  }
  return bcnt;
}

unsigned font_width_cap(const char *s, unsigned max_width) {
  unsigned pxcnt = 0, bcnt = 0;
  while (s[bcnt]) {
    unsigned chwidth = char_advance(utf8_decode(&s[bcnt]));
    unsigned newwidth = pxcnt + chwidth;
    if (newwidth > max_width)
      break;
    pxcnt = newwidth;
    bcnt += utf8_chlen(&s[bcnt]);
  }
  return bcnt;
}

unsigned font_width_cap_space(const char *s, unsigned max_width, unsigned *outwidth) {
  unsigned pxcnt = 0, bcnt = 0, max_cnt = 0, max_w = 0;
  while (s[bcnt]) {
    if (s[bcnt] == ' ') {
      max_cnt = bcnt;
      max_w = pxcnt;
    }

    unsigned chwidth = char_advance(utf8_decode(&s[bcnt]));
    unsigned newwidth = pxcnt + chwidth;
    if (newwidth > max_width) {
      *outwidth = max_w;
      return max_cnt;
    }
    pxcnt = newwidth;
    bcnt += utf8_chlen(&s[bcnt]);
  }
  *outwidth = pxcnt;
  return bcnt;
}

// Writes the two pixel columns (lo: even x, hi: odd x) of a glyph slice to the VRAM, one
// halfword per row. VRAM can't do byte writes, so a single pixel needs a read-modify-write, but
// two set pixels (or none) don't. Each bit of lo/hi is a row (bit 0 is the first one).
static inline __attribute__((always_inline))
void put_pair(volatile uint16_t *p, unsigned pitch16, unsigned lo, unsigned hi, unsigned c16) {
  while (lo | hi) {
    const unsigned s = (lo & 1) | ((hi & 1) << 1);
    if (s == 3)
      *p = c16;
    else if (s == 1)
      *p = (*p & 0xFF00) | (c16 & 0x00FF);
    else if (s == 2)
      *p = (*p & 0x00FF) | (c16 & 0xFF00);
    lo >>= 1;
    hi >>= 1;
    p += pitch16;
  }
}

// Renders text into an 8 bit framebuffer that sits behind a 16 bit bus (GBA VRAM).
// The first "skip" columns of the text are dropped, and at most "maxcols" columns are drawn.
// Columns are emitted in pairs that share a VRAM halfword.
ARM_CODE IWRAM_CODE NOINLINE
static void draw_text_core(const char *s, uint8_t *buffer, unsigned skip, unsigned maxcols,
                           unsigned pitch, unsigned color) {
  const unsigned c16 = color * 0x0101;
  const unsigned p16 = pitch >> 1;
  const unsigned rowmask = font_row_mask;

  volatile uint16_t *dst;
  unsigned lo = 0;
  bool have_lo = false;       // The even column of the current halfword is waiting for its pair
  if ((uintptr_t)buffer & 1) {
    dst = (volatile uint16_t*)(buffer - 1);
    have_lo = true;           // Starting at an odd pixel: the even column is empty
  } else {
    dst = (volatile uint16_t*)buffer;
  }

  #define EMIT_COLUMN(col) do {                           \
      if (skip) { skip--; break; }                        \
      if (!maxcols) goto done;                            \
      maxcols--;                                          \
      if (!have_lo) { lo = (col); have_lo = true; }       \
      else { put_pair(dst, p16, lo, (col), c16); dst++; have_lo = false; } \
    } while (0)

  while (*s) {
    t_char_render_info chinfo;
    const uint32_t code = utf8_decode(s);
    if (!lookup_chptr(code, &chinfo))
      lookup_chptr(MISSING_CHAR, &chinfo);
    s += utf8_chlen(s);

    const unsigned ncols = chinfo.char_width;
    const unsigned totalcols = ncols + chinfo.spacing_cols;
    if (skip >= totalcols) {      // Entirely scrolled out
      skip -= totalcols;
      continue;
    }

    for (unsigned i = 0; i < ncols; i++) {
      unsigned ch = chinfo.data[0][i];
      for (unsigned c = 1; c < chinfo.nchars; c++)
        ch |= chinfo.data[c][i];
      EMIT_COLUMN(ch & rowmask);
    }
    // Add optional columns of empty space
    for (unsigned i = 0; i < chinfo.spacing_cols; i++)
      EMIT_COLUMN(0);
  }

done:
  #undef EMIT_COLUMN
  if (have_lo)
    put_pair(dst, p16, lo, 0, c16);
}

void draw_text_idx8_bus16_range(const char *s, uint8_t *buffer, unsigned skip, unsigned maxcols, unsigned pitch, uint8_t color) {
  draw_text_core(s, buffer, skip, maxcols, pitch, color);
}

void draw_text_idx8_bus16(const char *s, uint8_t *buffer, unsigned pitch, uint8_t color) {
  draw_text_core(s, buffer, 0, 0x7FFFFFFF, pitch, color);
}

// Glyph columns of a text (bit n of a column is row n of the 16 row cell), for renderers that
// rasterize the text themselves. Drops the first "skip" columns and writes at most "maxcols".
// Returns the number of columns written.
ARM_CODE IWRAM_CODE NOINLINE
unsigned font_text_cols(const char *s, uint16_t *out, unsigned skip, unsigned maxcols) {
  unsigned n = 0;
  while (*s && n < maxcols) {
    t_char_render_info chinfo;
    const uint32_t code = utf8_decode(s);
    if (!lookup_chptr(code, &chinfo))
      lookup_chptr(MISSING_CHAR, &chinfo);
    s += utf8_chlen(s);

    const unsigned ncols = chinfo.char_width;
    const unsigned totalcols = ncols + chinfo.spacing_cols;
    if (skip >= totalcols) {
      skip -= totalcols;
      continue;
    }
    for (unsigned i = 0; i < totalcols; i++) {
      if (skip) {
        skip--;
        continue;
      }
      unsigned ch = 0;
      if (i < ncols) {
        ch = chinfo.data[0][i];
        for (unsigned c = 1; c < chinfo.nchars; c++)
          ch |= chinfo.data[c][i];
      }
      out[n++] = ch;
      if (n >= maxcols)
        return n;
    }
  }
  return n;
}
