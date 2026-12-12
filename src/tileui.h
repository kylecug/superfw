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

#ifndef _TILEUI_H_
#define _TILEUI_H_

#include <stdint.h>
#include <stdbool.h>

// Tile mode (mode 0) renderer of the menu.
//
// The menu code keeps drawing the same shapes and texts every frame, but they are only recorded
// (a list of commands, cheap). At the end of the frame the screen is cut in strips of 8 pixel rows
// (a row of tiles): a strip is only rasterized again (into 4bpp tiles) when the commands that touch
// it changed. Moving things are done by the hardware (scroll registers, sprites), so most animated
// frames rasterize nothing at all.
//
// Layers (all 4bpp, palette bank TL_PALBANK):
//   TL_OVL:  BG0, windows on top of the page (START window, pop-ups, alerts, toast). Screen space.
//   TL_PAGE: BG1, the page (tab bar, footer, list background, cover panel). Screen space.
//   TL_LIST: BG2, the rows of the lists. List (content) space: the rows never move in it, the list
//            scrolls with the BG2 scroll register (a ring of 256 lines, strips are allocated on demand).

#define TL_OVL      0
#define TL_PAGE     1
#define TL_LIST     2
#define TL_LAYERS   3

#define TL_PALBANK  2        // Palette bank (entries 32..47) used by the tiles

// BGxCNT values and map/char locations (see tileui.c)
#define TL_BG0CNT   (0x0000 | (2 << 2) | (31 << 8))    // Overlay: priority 0
#define TL_BG1CNT   (0x0003 | (0 << 2) | (30 << 8))    // Page: priority 3
#define TL_BG2CNT   (0x0002 | (1 << 2) | (29 << 8))    // List: priority 2

// Sets the nibble (palette bank entry) used for a menu color (8 bit palette index).
void tl_colormap(unsigned color8, unsigned nibble);

// Starts a new frame: forgets the recorded commands.
void tl_begin(void);
// Selects the layer the following commands go to.
void tl_layer(unsigned layer);
unsigned tl_cur_layer(void);

// Clips the following commands to the columns [cl, cr) and, with dx != 0, makes them a sliding
// group (overlay layer, one per frame): drawn where they rest, the flip shows them dx pixels to the
// right (scrolled overlay, see tl_group()). tl_xform(0, 0, 240) is the default.
void tl_xform(int dx, int cl, int cr);
// The sliding group of this frame: offset, clip columns [cl, cr) and rows [y0, y1). False: none.
bool tl_group(int *dx, int *cl, int *cr, int *y0, int *y1);

// Recording. Y ranges are [y0, y1), clip rows are [cy0, cy1).
void tl_rect(int x0, int x1, int y0, int y1, unsigned color8);
// Vertical gradient over the palette nibbles nib0 .. nib0 + shades - 1 (dithered between them).
void tl_grad(int x0, int x1, int y0, int y1, unsigned nib0, unsigned shades);
void tl_round(int x, int y, int w, int h, unsigned color8, bool top_only, int cy0, int cy1);
void tl_rbox(int l, int r, int t, int b, unsigned outline8, int fill8, int cy0, int cy1);
void tl_text(const char *s, int x, int y, unsigned skip, unsigned maxcols, unsigned rowmask, unsigned color8);

// Rasterizes the strips that changed (can be called more than once per frame, it only adds the
// commands recorded since). list_sp is the list scroll (content line at the top of the viewport is
// list_y0 + list_sp), list_y0/list_y1 the viewport (screen lines). A negative list_y1 hides the list.
void tl_commit(int list_sp, int list_y0, int list_y1);

// Copies the strips rasterized since the last call to the VRAM (call it in the V-blank).
void tl_flush(void);
// Where they wait: TL_STAGE strips of TL_STAGE_BYTES (plain SDRAM, set before the first frame).
#define TL_STAGE        24
#define TL_STAGE_BYTES  (30 * 32)         // (TL_STRIP_TILES tiles)
extern volatile void *tl_stage_mem;

// Forgets what the VRAM holds (everything is rasterized again), and writes the maps.
void tl_reset_vram(void);

#ifdef EMU_SD
int tl_prof_lines(void);
#define TL_PROF(n, t0) (((volatile uint32_t*)0x09F00040)[n] += tl_prof_lines() - (t0))
#endif

#endif
