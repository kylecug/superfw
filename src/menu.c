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

#include <string.h>

#include "compiler.h"
#include "gbahw.h"
#include "patchengine.h"
#include "fatfs/ff.h"
#include "common.h"
#include "settings.h"
#include "util.h"
#include "utf_util.h"
#include "fonts/font_render.h"
#include "tileui.h"
#include "txtview.h"
#include "imgutil.h"
#include "txtchap.h"
#include "tjpgd/tjpgd.h"
#include "nanoprintf.h"
#include "messages.h"
#include "save.h"
#include "cheats.h"
#include "ingame.h"
#include "emu.h"
#include "recent.h"
#include "flash_mgr.h"
#include "flash.h"
#include "sha256.h"
#include "supercard_driver.h"

#include "res/icons.h"
#include "res/logo.h"

extern t_card_info sd_info;
extern bool fastew;
extern bool slowsd;

enum {
  MENUTAB_RECENT,        // Browses recently loaded ROMs (can be disabled / hidden)
  MENUTAB_ROMBROWSE,     // Browses ROMs and launches games.
  #ifdef SUPPORT_NORGAMES
  MENUTAB_NORBROWSE,     // Browses Flash games and launches them.
  #endif
  MENUTAB_SETTINGS,      // Unused as a tab (settings live in a pop-up), kept for icon numbering
  MENUTAB_UILANG,        // Unused (merged into settings), kept for icon numbering
  MENUTAB_TOOLS,         // Tools (advaned menu)
  MENUTAB_INFO,          // Info / About / Updater?
  MENUTAB_MAX,
};

#define ANIM_INITIAL_WAIT     128    // Intial wait (in anim cycles)

#define KEY_REPEAT_INITIAL    384    // Initial wait for key repeat
#define KEY_REPEAT_MID        160    // Next key presses
#define KEY_REPEAT_FAST        96    // End speed
#define KEY_REPEAT_CNT1         5

enum {
  POPUP_NONE,
  POPUP_GBA_LOAD,              // Load a GBA ROM
  POPUP_SAVFILE,               // Load/Store a SAV file
  POPUP_FWFLASH,               // Flash a new firmware image
  POPUP_FILE_MGR,              // Write ROM to flash, delete, hide/unhide...
#ifdef SUPPORT_NORGAMES
  POPUP_GBA_NORWRITE,          // Write a GBA ROM to NOR
  POPUP_GBA_NORLOAD,           // Launch a NOR game
#endif
  POPUP_TEXT,                  // Text reader (.txt files)
  POPUP_IMAGE,                 // Image viewer (.bmp files)
  POPUP_SYSTEM,                // START window: settings groups, tools and info (tabs, L/R switch)
};

// File list layout, it depends on the selected font size (see ui_font_init).
// Glyphs and icons live in 16 pixel cells (glyphs are 12 or 10 pixels tall, icons 12 rows tall),
// so the cell starts a few pixels above the row (cell_dy) to center them.
typedef struct {
  uint8_t y0;            // Top of the first row (below the 16 pixel tab bar)
  uint8_t rowh;          // Row height
  uint8_t rows;          // Rows per page
  uint8_t footer_y;      // Footer bar position and height
  uint8_t footer_h;
  uint8_t footer_txt_y;  // Footer text Y position (top of the 16 pixel cell)
  uint8_t cell_dy;       // Row top - cell top
} t_list_layout;

static const t_list_layout list_layout_12 = { 17, 14,  9, 144, 16, 144, 1 };   // 12px font
static const t_list_layout list_layout_10 = { 16, 12, 11, 148, 12, 146, 2 };   // 10px font
static t_list_layout lay = { 17, 14,  9, 144, 16, 144, 1 };

#define LIST_Y0                    (lay.y0)
#define LIST_ROWH                  (lay.rowh)
#define LIST_FOOTER_Y              (lay.footer_y)
#define LIST_FOOTER_H              (lay.footer_h)
#define LIST_FOOTER_TXT_Y          (lay.footer_txt_y)
#define BROWSER_ROWS               (lay.rows)
#define RECENT_ROWS                (lay.rows)
#define NORGAMES_ROWS              (lay.rows)
// Top of a list row, and Y position for text/icons.
#define LIST_ROW_Y(i)         (LIST_Y0 + (i) * LIST_ROWH)
#define LIST_CELL_Y(i)        (LIST_ROW_Y(i) - lay.cell_dy)

// ---- UI animations ---------------------------------------------------------------------------
// Positions are kept in 1/16 pixels and glide towards their target a bit every frame (ease out).
typedef struct { int cur, tgt; } t_anim;

static unsigned anim_frames = 1;                   // Frames since the last render (the animations advance by this)
// Set while rendering whenever something still moves (animations, fades, scrolling text...): the
// next frame has to be rendered even if no key is pressed. Otherwise the screen can stay as is.
static bool render_busy = false;
// Image viewer, going to the next picture: BG2 offset (pixels, the picture moves left when it is
// positive) and how dark it is (BLDY)
static int img_bgx;
static unsigned img_dark, img_dark_on;    // (img_dark_on: the value on screen)
static int clip_y0 = 0, clip_y1 = SCREEN_HEIGHT;   // Vertical clip of fill_rect and the text helpers

// The menu is drawn with tiles (mode 0, see tileui.h) except for the text reader and the image
// viewer, that use the bitmap mode (mode 4) like the old menu did. In tile mode the drawing helpers
// below record commands instead of writing pixels (their "frame" argument is not used).
static bool tilemode = false;

static void anim_snap(t_anim *a, int v) {
  a->cur = a->tgt = v;
}

static void anim_to(t_anim *a, int v) {
  a->tgt = v;
  if (!ui_anim)
    a->cur = v;
}

static void anim_step(t_anim *a) {
  for (unsigned f = 0; f < anim_frames && a->cur != a->tgt; f++) {
    // Eases out, but never slower than a pixel per frame: the move ends with even 1 pixel steps
    // (snapping the last bit at once looked like a small bump once the list had almost stopped).
    const int d = a->tgt - a->cur;
    int s = (d * 5) / 16;
    if (s > -16 && s < 16)
      s = d > 16 ? 16 : d < -16 ? -16 : d;
    a->cur += s;
  }
  if (a->cur != a->tgt)
    render_busy = true;
}

// Code that runs once in a while (loading, saving, scanning): built for size, the EWRAM is full.
#define SIZE_OPT __attribute__((optimize("Os")))

// A selection bar (or a scroll offset) that glides to its target, in pixels. It snaps to the target
// when the thing it belongs to changes (key) or was not drawn in the previous frame.
typedef struct { t_anim a; int key; unsigned serial; } t_glide;
static unsigned render_serial;                     // Counts the rendered frames

// Pages of the windows (START window tabs and info panels, pop-up tabs) slide in from the side
// they come from, like the lists do. The key that switches the page sets pane_dir (+1: the next
// page, it comes from the right). The content is drawn moved and clipped to the window (tile mode).
#define PANE_DIST      48
#define PANE_FRAMES    12
static int pane_dir;
static int pane_dx, pane_cl, pane_cr;             // Content being drawn: offset and clip (icons)
typedef struct { int key; unsigned serial; int dir; unsigned t; } t_pane;
static t_pane sys_pane = { .key = -1 }, pop_pane = { .key = -1 };

static int pane_slide(t_pane *p, int key) {
  const bool drawn = p->serial + 1 == render_serial;     // (drawn in the previous frame)
  p->serial = render_serial;
  if (!drawn || !tilemode)
    p->dir = 0;
  else if (key != p->key) {
    p->dir = ui_anim ? pane_dir : 0;
    p->t = 0;
  } else if (p->dir)
    p->t += MIN(anim_frames, 2);
  p->key = key;
  if (p->t >= PANE_FRAMES)
    p->dir = 0;
  if (!p->dir)
    return 0;
  render_busy = true;
  const int r = PANE_FRAMES - p->t;          // Ease out (cubic)
  return p->dir * PANE_DIST * r * r * r / (PANE_FRAMES * PANE_FRAMES * PANE_FRAMES);
}

static void pane_begin(int dx, int cl, int cr) {
  pane_dx = dx;
  pane_cl = cl;
  pane_cr = cr;
  if (tilemode)
    tl_xform(dx, cl, cr);
}

static void pane_end(void) {
  pane_dx = 0;
  if (tilemode)
    tl_xform(0, 0, SCREEN_WIDTH);
}

static int glide(t_glide *g, int key, int v) {
  if (g->key != key || g->serial + 1 != render_serial)
    anim_snap(&g->a, v * 16);
  else {
    anim_to(&g->a, v * 16);
    anim_step(&g->a);
  }
  g->key = key;
  g->serial = render_serial;
  return g->a.cur / 16;
}

// Masks the glyph rows that fall out of the clip rectangle (a glyph cell is 16 rows tall).
static inline void clip_text(int y) {
  uint16_t m = 0xFFFF;
  if (y < clip_y0 || y + 16 > clip_y1) {
    m = 0;
    for (int j = 0; j < 16; j++)
      if (y + j >= clip_y0 && y + j < clip_y1)
        m |= 1U << j;
  }
  font_row_mask = m;
}

// ---- Rounded shapes ------------------------------------------------------------------------------
// Pixels cut from the left and right of the rows of a corner (distance to the top/bottom edge: 0, 1, 2, 3).
static const uint8_t round_inset[4] = { 3, 2, 1, 1 };

// Fills the pixels [x0, x1) of a row, honoring the vertical clip. VRAM has no byte writes, so an
// odd start or end is a read-modify-write of its halfword.
static void span8(volatile uint8_t *frame, int y, int x0, int x1, uint8_t color) {
  if (y < clip_y0 || y >= clip_y1 || x1 <= x0)
    return;
  if (tilemode) {
    tl_rect(x0, x1, y, y + 1, color);
    return;
  }
  volatile uint16_t *row = (volatile uint16_t*)&frame[y * SCREEN_WIDTH];
  if (x0 & 1) {
    row[x0 >> 1] = (row[x0 >> 1] & 0x00FF) | ((unsigned)color << 8);
    x0++;
  }
  if (x1 & 1) {
    x1--;
    row[x1 >> 1] = (row[x1 >> 1] & 0xFF00) | color;
  }
  if (x1 > x0)
    dma_memset16(&frame[y * SCREEN_WIDTH + x0], dup8(color), (x1 - x0) / 2);
}

// Solid rectangle with rounded corners (top: only the upper corners are rounded).
static void round_fill(volatile uint8_t *frame, int x, int y, int w, int h, uint8_t color, bool top_only) {
  if (tilemode) {
    tl_round(x, y, w, h, color, top_only, clip_y0, clip_y1);
    return;
  }
  for (int i = 0; i < h; i++) {
    int d = top_only ? i : (i < h - 1 - i ? i : h - 1 - i);
    const int ins = d < 4 ? round_inset[d] : 0;
    span8(frame, y + i, x + ins, x + w - ins, color);
  }
}

// Rounded box: 2 pixel outline, optional filling (-1: transparent). Right/bottom are exclusive.
static void round_box(volatile uint8_t *frame, int l, int r, int t, int b, uint8_t outline, int fill) {
  if (tilemode) {
    tl_rbox(l, r, t, b, outline, fill, clip_y0, clip_y1);
    return;
  }
  const int h = b - t;
  for (int i = 0; i < h; i++) {
    const int d = i < h - 1 - i ? i : h - 1 - i;
    const int ins = d < 4 ? round_inset[d] : 0;
    const int xa = l + ins, xb = r - ins;
    if (d < 2)
      span8(frame, t + i, xa, xb, outline);
    else {
      span8(frame, t + i, xa, xa + 2, outline);
      span8(frame, t + i, xb - 2, xb, outline);
      if (fill >= 0)
        span8(frame, t + i, xa + 2, xb - 2, fill);
    }
  }
}

// Bumped whenever a file list changes under the cursor (the cover has to be looked up again).
static unsigned art_gen = 0;

// Selection bar and scroll position of the three file lists (recent, browser, NOR).
static struct {
  t_anim sel, scr;      // In list space (entry * row height * 16)
  bool valid;           // False: jump to the targets (page switch, list reloaded)
} listanim[3];

// First entries reserved for the logo palette.
#define FG_COLOR         16
#define BG_COLOR         17
#define FT_COLOR         18
#define HI_COLOR         19
#define IGM_PAL_FG      240
#define IGM_PAL_BG      241
#define IGM_PAL_HI      242
#define IGM_PAL_SH      243
#define IGM_PAL_BL      244
#define SEL_COLOR       255

#define FLASH_GO_KEYS          (KEY_BUTTUP|KEY_BUTTL|KEY_BUTTR)

enum {
  ToolsSDRAMTest = 0,
  ToolsSRAMTest,
  ToolsBatteryTest,
  ToolsSDBench,
  ToolsFlashBak,
  #ifdef SUPPORT_NORGAMES
  ToolsFlashClr,
  #endif
  ToolsReboot,      // (after a change that needs it, like the font size)
  ToolsMAX,
};

enum {
  SettTitle1 = 0,
  SettHotkey,
  SettBootType,
  SettFastSD,
  #ifdef SUPPORT_NORGAMES
  SettVerifyNOR,
  #endif
  SettFastEWRAM,
  SettSaveLoc,
  #ifdef SUPPORT_NORGAMES
  SettSaveLocNOR,
  #endif
  SettSaveBkp,
  SettStateLoc,
  SettCheatEn,
  SettTitle2,
  DefsPatchEng,
  DefsGamMenu,
  DefsRTCEnb,
  DefsRTCVal,
  DefsRTCSpeed,
  DefsLoadPol,
  DefsSavePol,
  DefsPrefDS,
  SettUiTheme,
  SettUiLang,
  SettUiASpd,
  #ifdef BUNDLE_FONT10
  SettUiFont,
  #endif
  SettUiHid,
  SettUiAnim,
  SettUiFx,
  SettUiSound,
  SettUiArt,
  SettSave,
  SettMAX
};

// The settings window shows the settings split in groups (L/R switch between them).
enum {
  SetGrpUI,
  SetGrpSys,
  SetGrpSave,
  SetGrpGame,
  SetGrpCNT
};

enum {
  DefsSave     = 4,
  DefsMAX      = 4,
};

enum {
  GbaLoadPopInfo  = 0,
  GbaLoadPopLoadS = 1,
  GbaLoadPopPatch = 2,
  GbaLoadCNT      = 3,

  GbaNorWrPatch   = 1,
  GbaNorWrCNT     = 2,

  GbaNorLoad      = 1,
  GbaNorLoadCNT   = 2,
};

enum {
  GBAInfoCNT   = 1,
  GBALoadButt  = 0,

  GBALdSetCNT    = 5,
  GBALdSetLoadP  = 0,
  GBALdSetSaveP  = 1,
  GBALdSetRTC    = 2,
  GBALdSetCheats = 3,
  GBALdRemember  = 4,

  GBAPatchCNT  = 5,
  GBALoadPatch = 0,
  GBASavePatch = 1,
  GBAInGameMen = 2,
  GBARTCPatch  = 3,
  GBAPatchGen  = 4,
};

enum {
  SaveWrite  = 0,
  SavLoad    = 1,
  SavClear   = 2,
  SavQuit    = 3,
  SavMAX     = 3,
};

enum {
  FlashingReady    = 0,
  FlashingLoading  = 1,
  FlashingChecking = 2,
  FlashingErasing  = 3,
  FlashingWriting  = 4,
};

enum {
  FiMgrDelete,
  FiMgrHide,
#ifdef SUPPORT_NORGAMES
  FiMgrWriteNOR,
#endif
  FiMgrToUTF8,      // (only shown for .txt files, it must be the last one)
  FiMgrCNT
};

typedef struct {
  // ROM information
  char romfn[MAX_FN_LEN];             // File to load/write
  uint32_t romfs;                     // File ROM size
  char gcode[5];                      // ASCII sanitized game code.
  t_rom_header romh;                  // ROM header (for info purposes)
  // Patching info
  t_patch patches_datab;              // Loaded patches (from DB)
  t_patch patches_cache;              // Loaded patches (from patch engine's cache)
  bool patches_datab_found;           // Whether we had a patch match in the database
  bool patches_cache_found;           // Same but for the patch cache
  // Patching configuration
  t_patch_policy patch_type;          // Patching type
  bool use_dsaving;                   // Whether we use direct-saving mode
  bool ingame_menu_enabled;           // Enable the in-game menu.
  bool rtc_patch_enabled;             // Patch for RTC workarounds.
} t_load_gba_info;

typedef struct {
  // Save read/write policies and info
  t_sram_load_policy sram_load_type;  // SRAM loading policy
  t_sram_save_policy sram_save_type;  // SRAM auto-saving policy
  char savefn[MAX_FN_LEN];            // Save file path.
  bool savefile_found;                // Whether there's a .sav file.
  // RTC config
  uint32_t rtcval;                    // Initial RTC value.
  // Cheats policy
  bool use_cheats;                    // Whether we want to load cheats to use them.
  bool cheats_found;                  // Whether there's a cheats file (not parsed tho!)
  unsigned cheats_size;               // Size of the cheat buffer
  char cheatsfn[MAX_FN_LEN];          // Cheats file path.
} t_load_gba_lcfg;

typedef void (*t_mrender_fn)(volatile uint8_t *frame);
typedef void (*t_mkeyupd_fn)(unsigned newkeys);

// Info and state for the menu tab
static struct {
  uint8_t menu_tab;
  uint8_t sys_tab;                // Tab of the START window (remembered)

  unsigned anim_state;            // Animation (text rotation) status.

  // Recent ROMs state
  struct {
    int selector;                 // Pointed file offset
    int seloff;                   // Entry at the top of the list
    int maxentries;               // Total file/dir count in current dir
  } recent;

  // ROM browser state
  struct {
    char cpath[MAX_FN_LEN];       // Current path
    int selector;                 // Pointed file offset
    int seloff;                   // Entry at the top of the list
    int filecount;                // Total file/dir count in current dir (unfiltered)
    int dispentries;              // Maximum number of visible entries (filtered)
    uint16_t selhist[16];         // History of directory offsets
  } browser;

  // Flash ROM browser state
  struct {
    int selector;                 // Pointed file offset
    int seloff;                   // Entry at the top of the list
    uint8_t maxentries;           // Total file/dir count in current dir
    uint8_t usedblks, freeblks;   // NOR usage info
  } fbrowser;

  // Main settings
  struct {
    int selector;                 // Pointed option (a Sett*/Defs* number, kept in sync with group/idx)
    uint8_t group;                // Current group (tab)
    uint8_t idx[SetGrpCNT];       // Selected row of each group (the last one is the save button)
  } set;

  // Tools menu
  struct {
    int selector;                 // Render panel
  } tools;

  // Info/About menu
  struct {
    int selector;                 // Render panel
    char tstr[64];                // Temp message render
  } info;
} smenu;

// Same but for popups.
static struct {
  const char *alert_msg;          // Extra pop-up message

  uint8_t pop_num;                // Current pop-up in display
  char submenu;                   // Which submenu tab we are in (if any)
  char selector;                  // Option selector (if any)
  unsigned anim;                  // Animation state

  // Pop up message (for whatever action). Allows returning to previous popup.
  struct {
    const char *message;
    const char *default_button;
    const char *confirm_button;
    void (*callback)(bool confirm);       // Function to call on "confirm".
    uint8_t option;                       // Selected button
    bool clear_popup_ok;                  // Whether any pop up must be cleared.
  } qpop;

  // RTC time set pop up, a bit special.
  struct {
    t_dec_date val;
    int selector;
    void (*callback)();                   // Function to call on "save"
  } rtcpop;

  union {
    // GBA launch ROM pop up menu
    struct {
      t_load_gba_info i;                  // ROM/Patch info and patch policy.
      t_load_gba_lcfg l;                  // ROM loading info and settings;
    } load;

    // Write GBA game to NOR memory
    struct {
      t_load_gba_info i;                  // ROM/Patch info and patch policy.
    } norwr;
    // Launch GBA game from NOR memory
    struct {
      t_load_gba_lcfg l;                  // ROM loading info and settings;
      const t_flash_game_entry *e;        // NOR game entry on RAM
    } norld;

    // Save file menu (.sav files)
    struct {
      char savfn[MAX_FN_LEN];             // SAV file to load/store/mangle
    } savopt;
    // Update menu (for .fw files)
    struct {
      char fn[MAX_FN_LEN];                // FW file to load and flash
      bool issfw;                         // The firmware is a superFW image.
      uint32_t superfw_ver;               // Reported FW version.
      uint32_t fw_size;                   // Size in bytes reported by stat.
      unsigned curr_state;                // Flashing FSM state.
    } update;

    // Not really a pop up, but used as "popup" data for menu questions.
    struct {
      char fn[MAX_FN_LEN];
      unsigned fs;
    } pdb_ld;
  } p;
} spop;

typedef struct {
  uint32_t filesize;
  uint16_t isdir;
  uint16_t attr;
  char fname[MAX_FN_LEN];
  uint16_t sortname[MAX_FN_LEN];       // Pre-decoded and sort-friendly name.
} t_centry;
_Static_assert (sizeof(t_centry) % 4 == 0, "t_centry must be word-friendly");

// Pointer to SDRAM, where we place some data:
//  - Scratch area 2MiB (for FW updates)
//  - File list order (~64KiB)
//  - File list filtered (~64KiB)
//  - Browser file information (~13MB)
//  - Recently played ROMs table (~64KiB)
//  - Font data (placed by the bootloader at the 15..16MB range)
// At the end of the SDRAM, ro-data can be loaded by the loader.
#define scratch_mem_size (2*1024*1024)
typedef struct {
  uint8_t scratch[scratch_mem_size];
  t_centry *fileorder[BROWSER_MAXFN_CNT];
  t_centry *filefilter[BROWSER_MAXFN_CNT];
  t_centry fentries[BROWSER_MAXFN_CNT];
  t_rentry rentries[RECENT_MAXFN_CNT];
  t_reg_entry_max nordata;
  uint32_t tl_stage[TL_STAGE * TL_STAGE_BYTES / 4];    // Strips the tile renderer copies at the V-blank
  uint32_t txt_cv[120 * 1024 / 4];                     // The lines of the text reader (CV_BYTES)
} t_sdram_state;

_Static_assert (sizeof(t_sdram_state) <= 14.5*1024*1024, "scratch SDRAM doesn't exceed 14.5MB");

t_sdram_state *sdr_state = (t_sdram_state*)0x08000000;
uint8_t *hiscratch = (uint8_t*)ROM_HISCRATCH_U8;

typedef struct {
  uint16_t x, y;
  unsigned tn;
} t_oamobj;

static bool enable_flashing = false;
static unsigned framen = 0;
static unsigned objnum = 0;
static t_oamobj fobjs[64];

// ---- Tile mode: state and the sprites the hardware moves (selection bar, scroll thumb, cover) ----
typedef struct { uint16_t a0, a1, a2; } t_rawobj;
static t_rawobj tobjs[48] __attribute__((section(".ewram")));
static unsigned tobjnum;

#define OBJ_LO_TILES   ((volatile uint8_t*)0x06010000)   // OBJ VRAM below the icons (tile mode only)
#define SPR_BAR_L      0          // 32x16 8bpp pieces of the list selection bar (in 32 byte units)
#define SPR_BAR_M      16
#define SPR_BAR_R      32
#define SPR_THUMB      48         // 8x8 piece of the scroll thumb
#define SPR_ART        64         // 3x3 32x32 sprites of the cover picture
#define OPAL_BAR       254        // OBJ palette entries: selection bar, scroll thumb
#define OPAL_THUMB     253
#define TL_NIB_BGGRAD  6          // Tile palette: background gradient (5 shades), a bars edge line
#define TL_NIB_EDGE    11         // and the bars gloss (4 shades)
#define TL_NIB_GLOSS   12
#define OPAL_BAR_HL    248        // Selection bar shades (top edge, upper half, lower half, bottom)
#define OPAL_BAR_1     249
#define OPAL_BAR_2     250
#define OPAL_BAR_3     251
#define OPAL_BAR_4     252

static int list_sp;               // List scroll (pixels): content line list_vy0 + list_sp is at the top
static bool list_on;              // The list layer is shown in this frame
static int list_vy0, list_vy1;    // List viewport (screen lines)
// Window and blending registers of the tile mode, written at V-blank with the rest (menu_flip)
static struct {
  uint16_t win0h, win0v, win1h, win1v, winin, winout, bldcnt, bldalpha, bldy;
  int16_t pane_dx;                // A page slides (tl_xform group): overlay scroll, see menu_flip()
  uint8_t objwin_y0, objwin_y1;   // and the list viewport (sprite window) then
} tl_regs;
static int list_vx1;              // and where the list ends on the right (the info panel follows)
static int list_dx;               // Horizontal offset of the list (folder and tab transitions)
#define LT_DIST        64         // Pixels the list slides in from
#define LT_FRAMES      14         // and how long it takes
static int ovl_dy;                // Overlay layer offset (the START window slides with the scroll register)
static bool ovl_slide_ok;         // Nothing else is on the overlay: the START window can slide that way
static unsigned art_spr_gen = ~0U;

static void tobj_add(unsigned a0, unsigned a1, unsigned a2) {
  if (tobjnum < sizeof(tobjs) / sizeof(tobjs[0]))
    tobjs[tobjnum++] = (t_rawobj){ a0, a1, a2 };
}

unsigned lang_lookup(uint16_t code) {
  for (unsigned i = 0; i < LANG_COUNT; i++)
    if (lang_codes[i] == code)
      return i;

  return 0;  // Fallback to default (english)
}

inline uint16_t curr_pressed_keys() {
  return REG_KEYINPUT ^ 0x3FF;
}

uint16_t lang_getcode() {
  return lang_codes[lang_id];
}

inline bool isascii(char code) {
  // Abuse signed :D
  return code >= 32;
}

// Uses the FAT attribute and also the unix filename convention.
inline bool ishidden(const t_centry *e) {
  return (e->attr & AM_HID) || e->fname[0] == '.';
}

bool is_superfw(const t_rom_header *h) {
  return !memcmp(&h->data[SUPERFW_COMMENT_DOFFSET], "SUPERFW~DAVIDGF", 16);
}

static int strcmp16(const uint16_t *a, const uint16_t *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a - *b;
}

NOINLINE int filesort(const void *a, const void *b) {
  const t_centry *ca = *(t_centry**)a;
  const t_centry *cb = *(t_centry**)b;

  // Directories some up first.
  if (ca->isdir != cb->isdir)
    return cb->isdir - ca->isdir;

  // Other files are string-ordered
  return strcmp16(ca->sortname, cb->sortname);
}

NOINLINE int romsort(const void *a, const void *b) {
  const t_flash_game_entry *ca = (t_flash_game_entry*)a;
  const t_flash_game_entry *cb = (t_flash_game_entry*)b;

  return strcasecmp(&ca->game_name[ca->bnoffset], &cb->game_name[cb->bnoffset]);
}

static void video_bitmap(void);
static void draw_central_text(const char *t, volatile uint8_t *frame, unsigned x, unsigned y);
#define DISPCNT_BITMAP   0x7444    // Mode 4, BG2, sprites (1D), windows 0 and 1

static void loadrom_progress(unsigned done, unsigned total) {
  // Draws and flips the buffer, do not care about vsync here. Only redraws when the percentage
  // changes (some callers report every few KB, a full redraw each time slows the load down).
  static int last_pct = -1;
  if (tilemode) {
    video_bitmap();
    last_pct = -1;
  }
  const unsigned pct = total ? MIN(done, total) * 100 / total : 100;   // (some callers overshoot)
  if ((int)pct == last_pct)
    return;
  last_pct = pct;

  volatile uint8_t *frame = &MEM_VRAM_U8[0xA000*framen];
  dma_memset16(&frame[0], dup8(BG_COLOR), SCREEN_WIDTH*SCREEN_HEIGHT/2);

  // A card in the middle: the percentage over a pill shaped progress bar
  const int pl = 40, pr = 200, pt = 54, pb = 106;
  const int bl = 56, br = 184, bt = 86, bb = 96;
  round_box(frame, pl, pr, pt, pb, FG_COLOR, HI_COLOR);
  round_box(frame, bl, br, bt, bb, FG_COLOR, BG_COLOR);
  const int w = (br - bl - 4) * pct / 100;     // The bar sits inside the track outline
  if (w)
    round_box(frame, bl + 2, bl + 2 + MAX(w, 8), bt + 2, bb - 2, SEL_COLOR, SEL_COLOR);

  char tmp[8];
  npf_snprintf(tmp, sizeof(tmp), "%u%%", pct);
  draw_central_text(tmp, frame, SCREEN_WIDTH / 2, pt + 9);

  dma_memset16(MEM_OAM, 0, 256);  // Clear icons

  REG_DISPCNT = DISPCNT_BITMAP | (framen << 4);
  framen ^= 1;
}

static bool loadrom_progress_abort(unsigned done, unsigned total) {
  loadrom_progress(done, total);

  // Capture A/B buttons to abort the progress
  return ((~REG_KEYINPUT) & KEY_BUTTSTA);
}


bool generate_patches_progress(const char *fn, unsigned fs) {
  // Open ROM and load it in the SDRAM. We load it in 4MB chunks. Not ideal but
  // we want to preserve the data loaded in the SDRAM (ie. fonts).
  FIL fd;
  FRESULT res = f_open(&fd, fn, FA_READ);
  if (res != FR_OK)
    return false;

  t_patch_builder pb;
  patchengine_init(&pb, fs);
  const unsigned max_hiscratch = 8*1024*1024;

  for (unsigned i = 0; i < fs; i += max_hiscratch) {
    for (unsigned j = 0; j < max_hiscratch && i + j < fs; j += 4096) {
      UINT rdbytes;
      uint32_t tmp[4096/4];
      if (FR_OK != f_read(&fd, tmp, sizeof(tmp), &rdbytes))
        return false;

      set_supercard_mode(MAPPED_SDRAM, true, false);
      dma_memcpy32(&hiscratch[j], tmp, sizeof(tmp)/4);
      set_supercard_mode(MAPPED_SDRAM, true, true);
      if (j & ~0x1FFFF)
        loadrom_progress((i*2 + j) >> 8, fs >> 7);
    }
    // Amount to process.
    unsigned blksize = MIN(max_hiscratch, fs - i);

    void upd_pe_prog(unsigned prog) {
      unsigned p = i*2 + blksize + prog*4;
      loadrom_progress(p >> 8, fs >> 7);
    }

    // Process patches. Adds them to the existing patchset.
    set_supercard_mode(MAPPED_SDRAM, true, false);
    patchengine_process_rom((uint32_t*)hiscratch, blksize, &pb, upd_pe_prog);
    set_supercard_mode(MAPPED_SDRAM, true, true);
  }

  f_close(&fd);
  patchengine_finalize(&pb);

  WRITE_LOG("Patch engine done. Found wcnt: %d save: %d (save mode: %d) irqh: %d rtc: %d",
            pb.p.wcnt_ops, pb.p.save_ops, pb.p.save_mode, pb.p.irqh_ops, pb.p.rtc_ops);

  // Proceed to write patches to their cache.
  return write_patches_cache(fn, &pb.p);
}

bool dump_flashmem_backup() {
  f_mkdir(SUPERFW_DIR);

  // Use a different file name to ensure we do not overwrite firmwares by
  // accident. This adds some minimal overhead.
  SHA256_State st;
  sha256_init(&st);

  FIL fd;
  FRESULT res = f_open(&fd, FLASHBACKUPTMP_FILEPATH, FA_WRITE | FA_CREATE_ALWAYS);
  if (res != FR_OK)
    return false;

  const unsigned fsize = flashinfo.size ? flashinfo.size : FW_MAX_SIZE_KB*1024;
  for (unsigned i = 0; i < fsize; i += 4*1024) {
    const uint8_t *faddr = (uint8_t*)(ROM_FLASHFIRMW_ADDR + i);

    uint32_t tmp[4096/4];
    set_supercard_mode(MAPPED_FIRMWARE, true, false);
    dma_memcpy32(tmp, faddr, 1024);
    set_supercard_mode(MAPPED_SDRAM, true, true);

    sha256_transform(&st, tmp, sizeof(tmp));

    UINT wrbytes;
    if (FR_OK != f_write(&fd, tmp, sizeof(tmp), &wrbytes) || wrbytes != sizeof(tmp)) {
      f_close(&fd);
      return false;
    }

    loadrom_progress(i >> 10, fsize >> 10);
  }

  f_close(&fd);

  // Calculate the final hash, use a hash prefix as the filename.
  uint8_t h256[32];
  sha256_finalize(&st, h256);

  char finalfn[64];
  npf_snprintf(finalfn, sizeof(finalfn), FLASHBACKUP_FILEPTRN,
               h256[0], h256[1], h256[2], h256[3]);
  f_rename(FLASHBACKUPTMP_FILEPATH, finalfn);

  return true;
}

void patch_gen_callback(bool confirm);

void sram_battery_test_callback(bool confirm) {
  if (confirm) {
    // Fill SRAM with some pseudorandom data to test later.
    sram_pseudo_fill();
    // Program a check on the next reboot!
    program_sram_check();

    spop.alert_msg = msgs[lang_id][MSG_SRAMTST_RDY];
  }
}


static const t_patch * get_game_patch(const t_load_gba_info *info) {
  return info->patch_type == PatchDatabase && info->patches_datab_found ? &info->patches_datab :
         info->patch_type == PatchEngine   && info->patches_cache_found ? &info->patches_cache : NULL;
}

bool ingame_menu_avail_sdram(const t_load_gba_info *info) {
  const t_patch *p = get_game_patch(info);
  // Necessary size to load the IGM (+fonts +cheats)
  const unsigned igm_reqsz = ROUND_UP2(ingame_menu_head.menu_rsize + font_block_size() + spop.p.load.l.cheats_size, 1024);

  // If the ROM is too big, must use some hole to load the menu.
  if (info->romfs > MAX_GBA_ROM_SIZE - igm_reqsz) {
    // Discard holes that are too small, or not well formed.
    if (!p || p->hole_size < igm_reqsz || p->hole_addr + p->hole_size > info->romfs)
      return false;   // Too big to fit the menu!
  }

  // Check if the patches exist and have proper IRQ support.
  return p && p->irqh_ops > 0;
}

bool ingame_menu_avail_flash(const t_load_gba_info *info) {
  const t_patch *p = get_game_patch(info);

  // Checks if the ROM is small enough so the last 4MiB block can be remapped.
  if (info->romfs > MAX_GBA_ROM_SIZE - NOR_BLOCK_SIZE) {
    // Otherwise find a gap to flash on NOR our tiny payload
    if (!p || p->hole_size < DIRSAVE_REQ_SPACE || p->hole_addr + p->hole_size > info->romfs)
      return false;   // Too big to fit!
  }

  // Check if the patches exist and have proper IRQ support.
  return p && p->irqh_ops > 0;
}

// Calculates whether DirectSaving can be used given some information.
bool dirsav_avail_sdram(const t_load_gba_info *info) {
  const t_patch *p = get_game_patch(info);

  // Check if there's enough space for it! (Placing it at the end).
  if (info->romfs > MAX_GBA_ROM_SIZE - DIRSAVE_REQ_SPACE) {
    if (!p || p->hole_size < DIRSAVE_REQ_SPACE || p->hole_addr + p->hole_size > info->romfs)
      return false;   // Too big to fit!
  }

  return (p && supports_directsave(p->save_mode));
}

bool dirsav_avail_flash(const t_load_gba_info *info) {
  const t_patch *p = get_game_patch(info);

  // Checks if the ROM is small enough so the last 4MiB block can be remapped.
  if (info->romfs > MAX_GBA_ROM_SIZE - NOR_BLOCK_SIZE) {
    // Otherwise find a gap to flash on NOR our tiny payload
    if (!p || p->hole_size < DIRSAVE_REQ_SPACE || p->hole_addr + p->hole_size > info->romfs)
      return false;   // Too big to fit!
  }

  return (p && supports_directsave(p->save_mode));
}

bool rtcemu_avail(const t_load_gba_info *info) {
  const t_patch *p = get_game_patch(info);
  return (p && p->rtc_ops);
}

static bool prepare_gba_info(
  t_load_gba_info *info, const t_rom_load_settings *st,
  const char *fn, uint32_t fs,
  bool load_sdram
) {
  // Pre-load ROM header
  if (preload_gba_rom(fn, fs, &info->romh))
    return false;

  // Fill/copy ROM info.
  if (fn != info->romfn)
    strcpy(info->romfn, fn);
  info->romfs = fs;

  // Sanitize the game code for display
  for (unsigned i = 0; i < 4; i++)
    info->gcode[i] = isascii(info->romh.gcode[i]) ? info->romh.gcode[i] : 0x1A;
  info->gcode[4] = 0;

  // Look up patches, have them handy.
  uint8_t gamecode[5] = {
    info->romh.gcode[0], info->romh.gcode[1],
    info->romh.gcode[2], info->romh.gcode[3],
    info->romh.version
  };
  set_supercard_mode(MAPPED_SDRAM, true, false);
  info->patches_datab_found = patchmem_lookup(gamecode, (uint8_t*)ROM_PATCHDB_U8, &info->patches_datab);
  set_supercard_mode(MAPPED_SDRAM, true, true);

  if (!info->patches_datab_found)
    WRITE_LOG("No patches in PatchDB found for '%s' with gamecode %c%c%c%c-%d",
              fn, gamecode[0], gamecode[1], gamecode[2], gamecode[3], (int)gamecode[4]);

  // Attempt to load any existing patch and check also the PE cache dir.
  info->patches_cache_found = load_rom_patches(fn, &info->patches_cache);
  if (!info->patches_cache_found) {
    WRITE_LOG("No patch file found for '%s'", fn);
    info->patches_cache_found = load_cached_patches(fn, &info->patches_cache);
    if (!info->patches_cache_found)
      WRITE_LOG("No patch file found in patches cache dir for '%s'", fn);
  }

  // If PatchAuto is selected, resolve it. Downgrade if not found.
  if (st->patch_policy == PatchAuto) {
    if (info->patches_cache_found)
      info->patch_type = PatchEngine;      // Try existing patches
    else if (info->patches_datab_found)
      info->patch_type = PatchDatabase;    // Try the database then
    else
      info->patch_type = PatchNone;
  }
  else {
    // Use the specified patch type.
    info->patch_type = st->patch_policy;

    // Downgrade to no patches if the specified was not found.
    if ((info->patch_type == PatchDatabase && !info->patches_datab_found) ||
        (info->patch_type == PatchEngine   && !info->patches_cache_found))
      info->patch_type = PatchNone;
  }

  // Fill defaults as requested if possible.
  bool allowds = load_sdram ? dirsav_avail_sdram(info) : dirsav_avail_flash(info);
  bool allowigm = load_sdram ? ingame_menu_avail_sdram(info) : ingame_menu_avail_flash(info);

  info->rtc_patch_enabled = st->use_rtc && rtcemu_avail(info);
  info->use_dsaving = st->use_dsaving && allowds;
  info->ingame_menu_enabled = st->use_igm && allowigm;

  return true;
}

static inline char cht_up(char c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
static bool cht_ext_ok(const char *e) {
  return e[0] == '.' && cht_up(e[1]) == 'C' && cht_up(e[2]) == 'H' && cht_up(e[3]) == 'T';
}

// Searches the cheat folder for the best match for a game code and version.
// Accepted names are XXXX-VV.cht or XXXX.cht. Match quality (higher is better):
//  3: same game code and version, 2: same game code (any version),
//  1: same first 3 chars of the code (different language/region letter, ie. fan translations).
static bool find_cheat_file(const char *gcode, uint8_t ver, char *out, unsigned outsz) {
  DIR d;
  if (FR_OK != f_opendir(&d, CHEATS_PATH))
    return false;

  int best = 0;
  while (1) {
    FILINFO info;
    if (f_readdir(&d, &info) != FR_OK || !info.fname[0])
      break;
    if (info.fattrib & AM_DIR)
      continue;

    const char *n = info.fname;
    unsigned len = strlen(n);
    // Only accept XXXX.cht or XXXX-VV.cht
    bool hasver = (len == 4 + 1 + 2 + 4 && n[4] == '-');
    if ((len != 4 + 4 && !hasver) || !cht_ext_ok(&n[len - 4]))
      continue;

    unsigned same = 0;
    while (same < 4 && cht_up(n[same]) == cht_up(gcode[same]))
      same++;
    if (same < 3)
      continue;

    int score = 1;
    if (same == 4) {
      score = 2;
      if (hasver) {
        char vs[3];
        npf_snprintf(vs, sizeof(vs), "%02x", ver);
        if (cht_up(n[5]) == cht_up(vs[0]) && cht_up(n[6]) == cht_up(vs[1]))
          score = 3;
      }
    }

    if (score > best) {
      best = score;
      npf_snprintf(out, outsz, CHEATS_PATH "%s", n);
      if (best == 3)
        break;
    }
  }
  f_closedir(&d);
  return best > 0;
}

static void prepare_gba_cheats(const char *gcode, uint8_t ver, t_load_gba_lcfg *data, const char *fn, bool prefer_cheats) {
  // Attempt to find a cheat file if cheats are enabled.
  data->cheats_size = 0;
  data->cheats_found = false;
  if (enable_cheats) {
    // First try a cheat file next to the ROM, with the same name.
    strcpy(data->cheatsfn, fn);
    replace_extension(data->cheatsfn, ".cht");
    data->cheats_found = check_file_exists(data->cheatsfn);
    if (!data->cheats_found) {
      WRITE_LOG("No cheat file found at '%s'", data->cheatsfn);
      // Search the cheat database by game ID (and version), falling back to looser matches.
      data->cheats_found = find_cheat_file(gcode, ver, data->cheatsfn, sizeof(data->cheatsfn));
      if (!data->cheats_found)
        WRITE_LOG("No cheat file found for %c%c%c%c-%02x", gcode[0], gcode[1], gcode[2], gcode[3], ver);
    }

    // Load the cheats into memory if found.
    if (data->cheats_found) {
      WRITE_LOG("Using cheat file '%s'", data->cheatsfn);
      // Load the cheats to the ROM area, just after the font pack. This is for easier relocation.
      uint8_t *cheat_area = (uint8_t*)(ROM_FONTBASE_U8 + font_block_size());
      unsigned max_area = 1536*1024 - font_block_size();    // 1.5MB is reserved at the end.
      int cheatsz = open_read_cheats(cheat_area, max_area, data->cheatsfn);
      if (cheatsz < 0)
        data->cheats_found = false;
      else
        data->cheats_size = cheatsz;

      WRITE_LOG("Loaded cheats returned %d", cheatsz);
    }
  }
  data->use_cheats = enable_cheats && data->cheats_found && prefer_cheats;
}

static void prepare_gba_settings(t_load_gba_lcfg *data, bool uses_dsaving, uint32_t rtcts, bool game_no_save) {
  // Calculate the .sav file name, and check its existance.
  data->savefile_found = check_file_exists(data->savefn);
  if (data->savefile_found)
    WRITE_LOG("Savefile found at '%s'", data->savefn);
  else
    WRITE_LOG("No savefile found for '%s'", data->savefn);

  // Use default settings (and file existance) to fill in default choice.
  // DirectSaving enabled overrides the other settings.
  if (uses_dsaving) {
    data->sram_load_type = data->savefile_found ? SaveLoadSav : SaveLoadReset;
    data->sram_save_type = SaveDirect;
  }
  else {
    data->sram_load_type = game_no_save         ? SaveLoadDisable :
                           !autoload_default    ? SaveLoadDisable :
                           data->savefile_found ? SaveLoadSav :
                                                  SaveLoadReset;
    data->sram_save_type = autosave_default && !game_no_save ? SaveReboot : SaveDisable;
  }

  data->rtcval = rtcts;
}


static void show_loading(void);

SIZE_OPT static void browser_open_gba(const char *fn, uint32_t fs, bool prompt_patchgen) {
  show_loading();     // (reads the header, patches and settings: takes a moment)
  if (fs > MAX_GBA_ROM_SIZE) {
    // The ROM is too big to be loaded!
    spop.alert_msg = msgs[lang_id][MSG_ERR_TOOBIG];
  } else {
    // Default to global settings (in case the file is not found).
    t_rom_load_settings ld_sett = {
      .patch_policy = patcher_default,
      .use_igm = ingamemenu_default,
      .use_rtc = rtcpatch_default,
      .use_dsaving = autosave_prefer_ds
    };
    t_rom_launch_settings lh_sett = {
      .use_cheats = true,              // Defaults to true (just preferred, might be disabled/N/A)
      .rtcts = rtcvalue_default
    };
    // Check for any game-specific config file, so we don't have to guess the config.
    // The config file can be partial, hence the defaults.
    load_rom_settings(fn, &ld_sett, &lh_sett);

    if (!prepare_gba_info(&spop.p.load.i, &ld_sett, fn, fs, true))
      spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
    else {
      const t_rom_header *rmh = &spop.p.load.i.romh;

      // If patch engine is selected but no patches found, prompt for generation.
      // If auto is selected and no patches nor DB entries found, do prompt too.
      bool no_patches = (ld_sett.patch_policy == PatchAuto &&
                         !spop.p.load.i.patches_datab_found && !spop.p.load.i.patches_cache_found);
      bool no_engine  = (ld_sett.patch_policy == PatchEngine && !spop.p.load.i.patches_cache_found);
      bool issfw = is_superfw(rmh);

      if (prompt_patchgen && !issfw && (no_patches || no_engine)) {
        // No patches found, ask the user if they want to generate patches
        // using the patch engine.
        spop.qpop.message = msgs[lang_id][no_patches ? MSG_Q1_NOPATCH : MSG_Q1_PATCHENG];
        spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
        spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
        spop.qpop.option = 0;
        spop.qpop.callback = patch_gen_callback;
        spop.qpop.clear_popup_ok = true;
        return;
      }

      // What if the game doesn't have a save method? Select sane defaults.
      const t_patch *p = get_game_patch(&spop.p.load.i);
      bool game_no_save = (p && p->save_mode == SaveTypeNone) || issfw;

      // Attempt to find a cheat file if cheats are enabled.
      prepare_gba_cheats((char*)&rmh->gcode[0], rmh->version, &spop.p.load.l, fn, lh_sett.use_cheats);

      // Load and set default and sane settings honoring defaults and preferences.
      sram_filename_calc(fn, spop.p.load.l.savefn, save_path_default);
      prepare_gba_settings(&spop.p.load.l, spop.p.load.i.use_dsaving, lh_sett.rtcts, game_no_save);

      // Show load ROM menu.
      spop.pop_num = POPUP_GBA_LOAD;
      spop.anim = 0;
      spop.submenu = GbaLoadPopInfo;
      spop.selector = GBALoadButt;
    }
  }
}

#ifdef SUPPORT_NORGAMES
SIZE_OPT static void browser_open_nor(const t_flash_game_entry * e) {
  show_loading();
  // Use attributes to determine patched save method.
  const bool game_no_save = GET_GATTR_SAVEM(e->gattrs) <= SaveTypeNone;
  const bool game_uses_dsaving = (e->gattrs & GATTR_SAVEDS);

  t_rom_launch_settings lh_sett = {
    .use_cheats = true,              // Defaults to true (just preferred, might be disabled/N/A)
    .rtcts = rtcvalue_default
  };
  load_rom_settings(e->game_name, NULL, &lh_sett);

  // Attempt to find a cheat file if cheats are enabled.
  prepare_gba_cheats((char*)&e->gamecode, e->gamever, &spop.p.norld.l, e->game_name, lh_sett.use_cheats);

  // Load and set default and sane settings honoring defaults and preferences.
  sram_filename_calc(e->game_name, spop.p.norld.l.savefn, save_path_nor_default);
  WRITE_LOG("loadp: %d savep: %d uses_ds: %d gamens: %d",
            spop.p.norld.l.sram_load_type, spop.p.norld.l.sram_save_type,
            game_uses_dsaving, game_no_save);
  prepare_gba_settings(&spop.p.norld.l, game_uses_dsaving, lh_sett.rtcts, game_no_save);

  // Save entry pointer
  spop.p.norld.e = e;

  // Show load ROM menu.
  spop.pop_num = POPUP_GBA_NORLOAD;
  spop.submenu = GbaLoadPopInfo;
  spop.selector = 0;
}
#endif

void patch_gen_callback(bool confirm) {
  // Generate patches if confirm was selected
  if (confirm) {
    generate_patches_progress(spop.p.load.i.romfn, spop.p.load.i.romfs);
    spop.alert_msg = msgs[lang_id][MSG_PATCHGEN_OK];
  }

  // Either way, show the popup screen afterwards without prompt
  browser_open_gba(spop.p.load.i.romfn, spop.p.load.i.romfs, false);
}

static void load_patchdb_action(bool confirm) {
  if (confirm) {
    FIL fd;
    FRESULT res = f_open(&fd, spop.p.pdb_ld.fn, FA_READ);
    if (res != FR_OK) {
      spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
      return;
    } else {
      for (unsigned off = 0; off < spop.p.pdb_ld.fs; off += 1024) {
        UINT rdbytes;
        uint32_t tmp[1024/4];
        if (FR_OK != f_read(&fd, tmp, sizeof(tmp), &rdbytes)) {
          spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
          return;
        }

        set_supercard_mode(MAPPED_SDRAM, true, false);
        dma_memcpy32(ROM_PATCHDB_U8 + off, tmp, sizeof(tmp)/4);
        set_supercard_mode(MAPPED_SDRAM, true, true);
      }
    }
    spop.alert_msg = msgs[lang_id][MSG_OK_GENERIC];
  }
}

unsigned guess_file_type(const uint8_t *header) {
  const t_rom_header *gbah = (t_rom_header*)header;
  union {
    uint32_t sig;
    uint32_t data[0];
  } *hdr = (void*)header;

  if (gbah->fixed == 0x96 && gbah->unit_code == 0x00 && gbah->devtype == 0x00 &&
      header[3] == 0xEA /* Starts with an unconditional branch */ &&
      validate_gba_header(header))
    return FileTypeGBA;
  else if (validate_gb_header(&header[0x100]))
    return FileTypeGB;
  else if (hdr->sig == 0x1A53454E)
    return FileTypeNES;
  else if (hdr->sig == 0x31424450)
    return FileTypePatchDB;
  else if (hdr->data[3] == 0x4B4E5320 && hdr->data[6] == 0x4E4F4954)
    return FileTypeNGP;

  return FileTypeUnknown;
}

static bool insert_recent_flush(const char *fn, unsigned flags) {
  // Insert element.
  smenu.recent.maxentries = insert_recent_fn(sdr_state->rentries, smenu.recent.maxentries, fn, flags);
  return recent_flush(sdr_state->rentries, smenu.recent.maxentries);
}

static bool delete_recent_flush(unsigned entry_num) {
  smenu.recent.maxentries = delete_recent(sdr_state->rentries, smenu.recent.maxentries, entry_num);

  smenu.recent.selector = MAX(0, MIN(smenu.recent.maxentries - 1, smenu.recent.selector));

  return recent_flush(sdr_state->rentries, smenu.recent.maxentries);
}

static void recent_reload() {
  listanim[MENUTAB_RECENT].valid = false;
  art_gen++;
  smenu.recent.selector = 0;
  smenu.recent.seloff = 0;
  smenu.anim_state = 0;
  smenu.recent.maxentries = recent_load(RECENT_FILEPATH, sdr_state->rentries);
}

void start_emu_game(const t_emu_loader *ldinfo, const char *fn, uint32_t fs) {
  show_loading();
  // Load: Sav/Reset Save: Reboot/Disable
  sram_filename_calc(fn, spop.p.load.l.savefn, save_path_default);
  t_sram_load_policy lp = check_file_exists(spop.p.load.l.savefn) ? SaveLoadSav : SaveLoadReset;
  unsigned errsave = prepare_sram_based_savegame(lp, SaveReboot, spop.p.load.l.savefn);
  if (errsave) {
    unsigned errmsg = (errsave == ERR_SAVE_BADSAVE)   ? MSG_ERR_SAVERD :
                                                        MSG_ERR_SAVEWR;
    spop.alert_msg = msgs[lang_id][errmsg];
  }
  else {
    // Try to load the emu and ROM, keep trying if there's more than one emulatior option.
    unsigned errcode = ERR_LOAD_NOEMU;
    while (ldinfo->emu_name) {
      if (recent_menu)
        insert_recent_flush(fn, FLAG_RECENT_SD);

      errcode = load_extemu_rom(fn, fs, ldinfo, loadrom_progress);
      if (errcode && errcode != ERR_LOAD_NOEMU)
        break;
      ldinfo++;
    }
    unsigned errmsg = (errcode == ERR_LOAD_NOEMU) ? MSG_ERR_NOEMU :
                                                    MSG_ERR_READ;
    spop.alert_msg = msgs[lang_id][errmsg];
  }
}

// Firmware (.fw) files: the user chooses between chain loading them (running them like a game,
// nothing gets modified) and flashing them (needs the flashing unlock and the key combo).
static char fwchoice_fn[MAX_FN_LEN];
static uint32_t fwchoice_size;

static void browser_open_fw_flash(const char *fn, uint32_t fs) {
  // A SuperFW firmware update is selected!
  if (!enable_flashing)
    spop.alert_msg = msgs[lang_id][MSG_FWUP_DISABLED];
  else if (fs > FW_MAX_SIZE_KB*1024 || (flashinfo.size && fs > flashinfo.size))
    spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRSZ];
  else {
    // Read the header and perform some more basic checks!
    FIL fd;
    FRESULT res = f_open(&fd, fn, FA_READ);
    if (res != FR_OK)
      spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRRD];
    else {
      UINT rdbytes;
      uint8_t tmp[512];
      if (FR_OK != f_read(&fd, tmp, sizeof(tmp), &rdbytes) || rdbytes != sizeof(tmp))
        spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRRD];
      else if (!validate_gba_header(tmp))  // Is it a valid GBA ROM header?
        spop.alert_msg = msgs[lang_id][MSG_FWUP_BADHD];
      else {
        spop.p.update.issfw = check_superfw(tmp, &spop.p.update.superfw_ver);
        spop.p.update.fw_size = fs;
        spop.p.update.curr_state = FlashingReady;
        spop.pop_num = POPUP_FWFLASH;
        strbcpy(spop.p.update.fn, fn, sizeof(spop.p.update.fn));
      }
      f_close(&fd);
    }
  }
}

static void fwchoice_callback(bool flash) {
  if (flash)
    browser_open_fw_flash(fwchoice_fn, fwchoice_size);
  else
    browser_open_gba(fwchoice_fn, fwchoice_size, true);    // Chain load
}

// ---- Text reader ---------------------------------------------------------------------------------
// .txt files open in a full screen reader. The file is loaded as UTF-8 into the high scratch area of
// the SDRAM (unused while the menu runs); GBK and UTF-16 files are converted while loading, with
// the GBK table (a bundled asset) unpacked at the start of that area when it is needed.
#define TXT_GBKTAB      ((volatile uint16_t*)ROM_HISCRATCH_U8)
#define TXT_BUF         (ROM_HISCRATCH_U8 + 0x10000)
#define TXT_MAXLEN      (10*1024*1024)
#define TXT_X           4

enum { TxtUTF8 = 0, TxtUTF16LE, TxtUTF16BE, TxtGBK };

static struct {
  char path[MAX_FN_LEN];
  int enc;            // Encoding of the file (TxtUTF8...)
  unsigned len;       // Bytes of text
  unsigned start;     // First byte (after an UTF-8 BOM)
  unsigned top;       // Start of the first line on screen
  unsigned next;      // Start of the line after the last one on screen
} txt;

static int txt_getb(unsigned off) {
  return TXT_BUF[off];
}

// The high 16MB of the SDRAM (where the text is) can only be accessed with the SD card interface
// unmapped (it takes that address space): no file access in between.
static inline void txt_mem(bool on) {
  set_supercard_mode(MAPPED_SDRAM, true, !on);
}
static t_txtsrc txt_src = { txt_getb, 0 };

static uint8_t txt_rot = 0;            // Clockwise quarter turns (0..3)
#define TXT_THEMES      8              // Day, night, parchment, book, eye care, unlit LCD, terminal, sakura (then: menu theme)
static uint8_t txt_space = 1;          // Line spacing (txt_space_px)
static uint8_t txt_theme = TXT_THEMES; // Page colors: one of txt_colors(), TXT_THEMES: the menu theme
static bool txt_full = false;          // Full screen: no top bar, no key hints
static uint8_t txt_auto = 0;           // Auto page turn (txt_auto_s)
static unsigned txt_autot;             // frame_count of the last page turn (or key)
static uint32_t txt_saved;             // Position written to the SD card last
#define TXT_SAVE_IDLE   180            // Frames without keys before a new position is saved
static const int8_t txt_space_px[4] = { -1, 0, 2, 4 };
static const uint8_t txt_auto_s[5] = { 0, 5, 10, 20, 30 };
static uint32_t txt_cfg_saved;         // Settings written to the SD card last
static uint32_t txt_cfg_pack(void) {
  return txt_rot | txt_space << 2 | txt_theme << 4 | (txt_full ? 1U : 0U) << 8 | txt_auto << 9;
}
SIZE_OPT NOINLINE static void txt_cfg_boot(void) {   // Reader settings: read from the SD card once per power on
  static bool done = false;
  if (!done) {
    done = true;
    const uint32_t c = txt_cfg_load();
    if (c <= 0xFFFF) {
      txt_rot = c & 3;
      txt_space = (c >> 2) & 3;
      txt_theme = MIN((c >> 4) & 15, TXT_THEMES);
      txt_full = (c >> 8) & 1;
      txt_auto = MIN((c >> 9) & 7, 4);
    }
    txt_cfg_saved = txt_cfg_pack();
  }
}
// The line buffer lives in unused sprite VRAM (after the icons, before the selector tile at the
// end): EWRAM and IWRAM are full. VRAM takes 16 bit writes only.
#define txt_lbuf        ((uint8_t*)(MEM_VRAM_OBJS + 0x2000))
static uint8_t c_bg, c_bar, c_txt, c_hi;     // Colors of the page

// Menu state
enum { TmRot, TmSpace, TmTheme, TmFull, TmAuto, TmJump, TmChap, TmMarks, TmCNT };
static struct {
  bool open;
  uint8_t view;        // 0: menu, 1: chapters, 2: bookmarks
  uint8_t sel;         // Menu row
  uint8_t pct;         // "Go to" value
  int lsel, lscr;      // List views: selection and first row
} tmenu;

// Chapters (found by txt_scan_chapters), stored in the scratch SDRAM after the text
#define TXT_CHAP        ((volatile uint32_t*)(ROM_HISCRATCH_U8 + 0xB00000))
#define TXT_CHAP_MAX    4096
static int txt_nchap = -1;             // -1: not looked for yet

// The page under the menu, kept in the scratch SDRAM while the menu is open: the menu is redrawn
// on top of a copy of it (drawing a turned page takes a while).
#define TXT_PAGE        (ROM_HISCRATCH_U8 + 0xB10000)
static struct {
  bool ok;
  uint32_t top;
  uint8_t rot, space, theme, full, hint;
} txt_pc;

// Canvas of the smooth scrolling (see "Smooth scrolling of the reader")
#define CV_BYTES   (120 * 1024)
#define CV_NOFF    96               // Line starts kept (ring)
#define CV_K0      0x10000          // Virtual line numbers start there (the Y stay positive)
#define cv_mem     ((volatile uint8_t*)sdr_state->txt_cv)
static struct {
  bool ok;
  uint8_t rot, space, theme, full, bg, fg;
  bool horiz;            // Turned page: the text scrolls along the screen X
  int sig;               // +1: the screen coordinate grows with the virtual Y, -1: against it
  int cap;               // Canvas positions along the scroll axis (rows, or bytes of a lane)
  int A, R, ua, rh, rows, tw, pw;
  int k0, k1;            // Lines [k0, k1) are drawn on the canvas
  int ktop;              // First line of the page
  t_anim pos;            // Virtual Y shown at the top of the page, 1/16 pixels
  unsigned gen;          // Changes whenever the canvas starts anew
  uint32_t off[CV_NOFF]; // Start of line k at off[k % CV_NOFF], for k in [k0, k1]
} cv __attribute__((section(".ewram")));
static struct { unsigned gen, pct; int y; uint32_t bars; } cv_buf[2] __attribute__((section(".ewram")));   // What each frame buffer shows


// Bookmarks of the current file
#define TXT_NMARKS      8
#define TXTMARKS_FILE   "/.superfw/txtmarks.bin"
#define TXTMARKS_RECS   64
typedef struct {
  uint32_t hash, cnt, off[TXT_NMARKS];
} t_txtmarks;
static t_txtmarks txt_marks;

static void show_loading(void);
static void show_toast(const char *msg);

// Output of the conversion: SDRAM takes 16 bit writes only, it goes through a small buffer.
static struct {
  uint8_t buf[512];
  unsigned n, pos;
  bool full;
} txw;

static void txw_flush(void) {
  for (unsigned i = 0; i < txw.n; i += 2)
    *(volatile uint16_t*)&TXT_BUF[txw.pos + i] = txw.buf[i] | (i + 1 < txw.n ? txw.buf[i + 1] << 8 : 0);
  txw.pos += txw.n;
  txw.n = 0;
}

static void txw_put(unsigned b) {
  if (txw.pos + txw.n >= TXT_MAXLEN) {
    txw.full = true;
    return;
  }
  txw.buf[txw.n++] = b;
  if (txw.n == sizeof(txw.buf))
    txw_flush();
}

static void txw_cp(unsigned cp) {
  if (cp < 0x80)
    txw_put(cp);
  else if (cp < 0x800) {
    txw_put(0xC0 | (cp >> 6));
    txw_put(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    txw_put(0xE0 | (cp >> 12));
    txw_put(0x80 | ((cp >> 6) & 0x3F));
    txw_put(0x80 | (cp & 0x3F));
  } else {
    txw_put(0xF0 | (cp >> 18));
    txw_put(0x80 | ((cp >> 12) & 0x3F));
    txw_put(0x80 | ((cp >> 6) & 0x3F));
    txw_put(0x80 | (cp & 0x3F));
  }
}

// Loads a text file into TXT_BUF as UTF-8 (the encoding is detected: a BOM means UTF-16 or UTF-8,
// otherwise it is UTF-8 if it looks like it, GBK if not). Returns the encoding, -1 on errors.
SIZE_OPT static int txt_load(const char *fn, unsigned *len, bool *trunc) {
  FIL fd;
  if (FR_OK != f_open(&fd, fn, FA_READ))
    return -1;
  uint8_t in[1024];
  UINT rd;
  if (FR_OK != f_read(&fd, in, sizeof(in), &rd)) {
    f_close(&fd);
    return -1;
  }
  const int enc = (rd >= 2 && in[0] == 0xFF && in[1] == 0xFE) ? TxtUTF16LE :
                  (rd >= 2 && in[0] == 0xFE && in[1] == 0xFF) ? TxtUTF16BE :
                  txt_is_utf8(in, rd) ? TxtUTF8 : TxtGBK;
  if (enc == TxtGBK) {
    // (unpacked every time: loading a ROM can overwrite the scratch area). The assets live in
    // the high 16MB too: the SD interface must be unmapped to even look them up.
    txt_mem(true);
    const void *tab = get_vfile_ptr("GBKT");
    if (tab)
      apunpack16((const uint8_t*)tab, (uint8_t*)TXT_GBKTAB);
    txt_mem(false);
    if (!tab) {
      f_close(&fd);
      return -1;
    }
  }

  txw.n = txw.pos = 0;
  txw.full = false;
  unsigned skip = (enc == TxtUTF16LE || enc == TxtUTF16BE) ? 2 : 0;    // (BOM)
  unsigned lead = 0, first = 0, half = 0, hisur = 0;
  if (enc == TxtUTF8) {
    // UTF-8 needs no conversion: whole chunks go to the SDRAM (16 bit copies, the chunks are even)
    unsigned pos = 0;
    while (rd && pos + rd <= TXT_MAXLEN) {
      txt_mem(true);
      dma_memcpy16(&TXT_BUF[pos], in, (rd + 1) / 2);
      txt_mem(false);
      pos += rd;
      if (FR_OK != f_read(&fd, in, sizeof(in), &rd))
        rd = 0;
    }
    f_close(&fd);
    *trunc = rd != 0;
    *len = pos;
    return enc;
  }

  while (rd && !txw.full) {
    txt_mem(true);
    for (unsigned i = skip; i < rd; i++) {
      const unsigned b = in[i];
      if (enc == TxtUTF8)
        txw_put(b);
      else if (enc == TxtGBK) {
        if (lead) {
          const unsigned cp = (b >= 0x40 && b <= 0xFE && b != 0x7F) ? TXT_GBKTAB[(lead - 0x81) * 191 + (b - 0x40)] : 0;
          lead = 0;
          if (cp)
            txw_cp(cp);
          else {
            txw_put('?');
            if (b < 0x80)
              txw_put(b);     // (a broken pair: keep the line breaks and such)
          }
        }
        else if (b < 0x80)
          txw_put(b);
        else if (b == 0x80)
          txw_cp(0x20AC);
        else if (b == 0xFF)
          txw_put('?');
        else
          lead = b;
      }
      else {
        if (!half) {
          first = b;
          half = 1;
          continue;
        }
        half = 0;
        const unsigned u = (enc == TxtUTF16LE) ? (first | (b << 8)) : ((first << 8) | b);
        if (u >= 0xD800 && u < 0xDC00)
          hisur = u;
        else if (u >= 0xDC00 && u < 0xE000) {
          if (hisur)
            txw_cp(0x10000 + ((hisur - 0xD800) << 10) + (u - 0xDC00));
          hisur = 0;
        } else {
          hisur = 0;
          txw_cp(u);
        }
      }
    }
    txt_mem(false);
    skip = 0;
    if (FR_OK != f_read(&fd, in, sizeof(in), &rd))
      rd = 0;
  }
  f_close(&fd);
  *trunc = txw.full;
  *len = txw.pos + txw.n;
  txt_mem(true);
  txw_flush();
  txt_mem(false);
  return enc;
}

SIZE_OPT static void text_open(const char *fn) {
  show_loading();
  unsigned len;
  bool trunc;
  const int enc = txt_load(fn, &len, &trunc);
  if (enc < 0) {
    spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
    return;
  }
  strbcpy(txt.path, fn, sizeof(txt.path));
  txt.enc = enc;
  txt.len = len;
  txt_src.len = len;
  insert_recent_flush(fn, FLAG_RECENT_SD);     // (it shows up in the recent tab too)
  // Back where it was left the last time
  unsigned pos = txt_pos_load(fn);
  txt_cfg_boot();
  txt_mem(true);
  txt.start = (enc == TxtUTF8 && len >= 3 && TXT_BUF[0] == 0xEF && TXT_BUF[1] == 0xBB && TXT_BUF[2] == 0xBF) ? 3 : 0;
  if (pos < txt.start || pos >= len)
    pos = txt.start;
  while (pos > txt.start && (TXT_BUF[pos] & 0xC0) == 0x80)
    pos--;
  txt_mem(false);
  txt.top = txt.next = pos;
  txt_saved = pos;
  txt_nchap = -1;               // (chapters are looked for when asked)
  txt_pc.ok = false;
  cv.ok = false;
  tmenu.open = false;
  txt_autot = frame_count;
  spop.pop_num = POPUP_TEXT;
  spop.anim = 0;
}

static void text_close(void) {
  txt_pos_save(txt.path, txt.top);
  if (txt_cfg_pack() != txt_cfg_saved)
    txt_cfg_save(txt_cfg_saved = txt_cfg_pack());
}

static void image_open(const char *fn);
static bool img_ext(const char *ext) {
  return !strcasecmp(ext, "bmp") || !strcasecmp(ext, "jpg") || !strcasecmp(ext, "jpeg");
}

SIZE_OPT NOINLINE static void browser_open(const char *fn, uint32_t fs) {
  const char *ext = find_extension(fn);
  if (ext && !strcasecmp(ext, "gba"))
    // GBA ROMs (most likely)
    browser_open_gba(fn, fs, true);
  else if (ext && !strcasecmp(ext, "sav")) {
    spop.pop_num = POPUP_SAVFILE;
    spop.selector = SavMAX;
    strbcpy(spop.p.savopt.savfn, fn, sizeof(spop.p.savopt.savfn));
  }
  else if (ext && !strcasecmp(ext, "txt"))
    text_open(fn);
  else if (ext && img_ext(ext))
    image_open(fn);
  else if (ext && !strcasecmp(ext, "fw")) {
    // Ask what to do with it: chain load (default button) or flash.
    strbcpy(fwchoice_fn, fn, sizeof(fwchoice_fn));
    fwchoice_size = fs;
    spop.qpop.message = msgs[lang_id][MSG_FWCH_Q];
    spop.qpop.default_button = msgs[lang_id][MSG_FWCH_RUN];
    spop.qpop.confirm_button = msgs[lang_id][MSG_FWCH_FLASH];
    spop.qpop.option = 0;
    spop.qpop.callback = fwchoice_callback;
    spop.qpop.clear_popup_ok = false;
  }
  else {
    // Any emulator-based console supported
    if (ext) {
      const t_emu_loader *ldinfo = get_emu_info(ext);
      if (ldinfo) {
        start_emu_game(ldinfo, fn, fs);
        return;
      }
    }

    // Attempt to load the file magic and detect what kind of file this is.
    if (fs >= 512) {
      FIL fi;
      if (FR_OK == f_open(&fi, fn, FA_READ)) {
        uint32_t tmphdr[512 / 4];
        UINT rdbytes;
        if (FR_OK == f_read(&fi, tmphdr, sizeof(tmphdr), &rdbytes) && rdbytes == sizeof(tmphdr)) {
          unsigned guesstype = guess_file_type((uint8_t*)tmphdr);
          switch (guesstype) {
          case FileTypeGBA:
            browser_open_gba(fn, fs, true); break;
          case FileTypeGB:
            start_emu_game(get_emu_info("gbc"), fn, fs);
            break;
          case FileTypeNES:
            start_emu_game(get_emu_info("nes"), fn, fs);
            break;
          case FileTypeNGP:
            start_emu_game(get_emu_info("ngp"), fn, fs);
            break;
          case FileTypePatchDB:
            strbcpy(spop.p.pdb_ld.fn, fn, sizeof(spop.p.pdb_ld.fn));
            spop.p.pdb_ld.fs = fs;
            spop.qpop.message = msgs[lang_id][MSG_Q3_LOADPDB];
            spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
            spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
            spop.qpop.option = 0;
            spop.qpop.callback = load_patchdb_action;
            spop.qpop.clear_popup_ok = false;
            break;
          default:
            spop.alert_msg = msgs[lang_id][MSG_ERR_UNKTYP];
            break;
          };
        }
        f_close(&fi);
      }
    }
  }
}

SIZE_OPT static void browser_reload_sort() {
  // We take the list of files and sort them using a list of pointers instead of
  // actually copying entries. Faster, less memory and allows us to play with it later.

  // Init pointer table, then sort them.
  for (unsigned i = 0; i < smenu.browser.filecount; i++)
    sdr_state->fileorder[i] = &sdr_state->fentries[i];

  heapsort4(sdr_state->fileorder, smenu.browser.filecount, sizeof(t_centry*) / sizeof(uint32_t), filesort);
}

static void browser_reload_filter() {
  // Process the sorted pointer table and filter out files that we don't want to display.

  unsigned fcount = 0;
  for (unsigned i = 0; i < smenu.browser.filecount; i++) {
    if (hide_hidden && ishidden(sdr_state->fileorder[i]))
      continue;

    sdr_state->filefilter[fcount++] = sdr_state->fileorder[i];
  }

  if (smenu.browser.selector >= fcount)
    smenu.browser.selector = fcount - 1;
  smenu.browser.seloff = MAX(0, smenu.browser.selector - BROWSER_ROWS / 2);
  smenu.browser.dispentries = fcount;
  listanim[MENUTAB_ROMBROWSE].valid = false;
  art_gen++;
}

// Loads a new directory list in the ROM browser.
// TODO: Implement filtering (.gba/.rom/.bin... etc) using settings
static void show_loading(void);

SIZE_OPT static void browser_reload() {
  smenu.anim_state = 0;
  show_loading();      // Reading a directory takes a moment

  unsigned fcount = 0;
  DIR d;
  if (FR_OK != f_opendir(&d, smenu.browser.cpath))
    return;   // FIXME: Implement error reporting!

  while (1) {
    FILINFO info;
    if (f_readdir(&d, &info) != FR_OK || !info.fname[0])
      break;

    if (fcount >= BROWSER_MAXFN_CNT)
      break;

    t_centry *e = &sdr_state->fentries[fcount++];
    e->filesize = (uint32_t) info.fsize;  // TODO: Support 4GB+ files?
    e->isdir = (info.fattrib & AM_DIR) ? 1 : 0;
    e->attr = info.fattrib;
    dma_memcpy16(e->fname, info.fname, MAX_FN_LEN/2);
    sortable_utf8_u16(info.fname, e->sortname);
  }
  f_closedir(&d);

  smenu.browser.filecount = fcount;

  // Sort and filter the new list of files/dirs
  browser_reload_sort();
  browser_reload_filter();
}

// Loads NOR game entries so they can be browsed.
static void flashbrowser_reload() {
  #ifdef SUPPORT_NORGAMES
  listanim[MENUTAB_NORBROWSE].valid = false;
  art_gen++;
  smenu.fbrowser.selector = 0;
  smenu.anim_state = 0;

  if (!flashmgr_load(ROM_FLASHMETA_ADDR, FLASH_METADATA_SIZE, (t_reg_entry*)&sdr_state->nordata))
    // No data found, reset the entries
    memset(&sdr_state->nordata, 0, sizeof(sdr_state->nordata));

  // Calculate block usage, free space, etc.
  smenu.fbrowser.usedblks = 0;
  for (unsigned i = 0; i < sdr_state->nordata.gamecnt; i++) {
    const t_flash_game_entry *e = &sdr_state->nordata.games[i];
    for (unsigned j = 0; j < MAX_GAME_BLOCKS; j++)
      if (e->blkmap[j])
        smenu.fbrowser.usedblks++;
  }
  smenu.fbrowser.freeblks = NOR_GAMEBLOCK_COUNT - smenu.fbrowser.usedblks;

  smenu.fbrowser.maxentries = sdr_state->nordata.gamecnt;
  heapsort4(sdr_state->nordata.games, smenu.fbrowser.maxentries, sizeof(t_flash_game_entry) / sizeof(uint32_t), romsort);
  #endif
}

// Tile mode: icons of the list rows are given in list space, the hardware clips them to the list
// viewport. The page icons go behind the overlay layer (priority 2), the overlay ones on top of it.
static bool icon_pos(unsigned *x, unsigned y, unsigned *oy, unsigned *prio) {
  int yy = (int)y;
  *prio = 0;
  if (tilemode) {
    const unsigned l = tl_cur_layer();
    if (l == TL_LIST) {
      *x = (*x + list_dx) & 0x1FF;
      yy -= list_sp;
      if (yy + 16 <= list_vy0 || yy >= list_vy1)
        return false;
    }
    else if (l == TL_OVL && pane_dx) {
      const int xx = (int)*x + pane_dx;
      if (xx < pane_cl || xx + 16 > pane_cr)
        return false;
      *x = (unsigned)xx;
    }
    *prio = l == TL_OVL ? 0 : 2;
  }
  *oy = (unsigned)yy & 0xFF;
  return objnum < sizeof(fobjs) / sizeof(fobjs[0]);
}

static inline void render_icon(unsigned x, unsigned y, unsigned iconn) {
  unsigned oy, prio;
  if (icon_pos(&x, y, &oy, &prio))
    fobjs[objnum++] = (t_oamobj){x, oy, 8*iconn | (prio << 10) };
}

// Game pop-ups (load a GBA ROM, write to / launch from NOR): a window on top of the page with
// L/R switched pages (info, options).
#define GP_L        10
#define GP_R        230
#define GP_T        32
#define GP_B        (GP_T + 112)
#define GP_ROW(i)   (GP_T + 20 + (i) * 14)      // Text of the option rows
#define GP_HELP     (GP_T + 93)                 // Help line
#define GP_VX       170                         // Center of the value column
#define GP_LX       (GP_L + 8)                  // Labels
#define GP_LW       (GP_VX - 44 - GP_LX)
#define GP_TW       (GP_R - GP_L - 16)          // Width of centered texts

// Selection bar of the option pages of the pop-ups.
static t_glide win_bar = { .key = -1 };          // Selection bar of the pop-up windows

static void popup_selbar(volatile uint8_t *frame, unsigned selector) {
  const int y = glide(&win_bar, spop.pop_num << 8 | spop.submenu, GP_ROW(selector) + 1);
  round_fill(frame, GP_L + 4, y, GP_R - GP_L - 8, 14, SEL_COLOR, false);
}

static inline void render_icon_trans(unsigned x, unsigned y, unsigned iconn) {
  unsigned oy, prio;
  if (icon_pos(&x, y, &oy, &prio))
    fobjs[objnum++] = (t_oamobj){x, oy | 0x0400, 8*iconn | (prio << 10) };
}

#define OBJ_SHAPE_WIDE   0x4000       // Shape 1 (16x8 with size 0), kept in the Y word

// Guess the file type based on the file name.
static unsigned guessicon(const char *path) {
  const char *ext = find_extension(path);

  if (ext) {
    static const struct {
      const char *ext;
      unsigned icon;
    } exticon[] = {
      {"gba", ICON_GBACART},
      {"gb",  ICON_GBCART},
      {"gbc", ICON_GBCCART},
      {"nes", ICON_NESCART},
      {"sms", ICON_SMSCART},
      {"gg",  ICON_GGCART},
      {"sg",  ICON_SGCART},
      {"sv",  ICON_SVCART},
      {"ngp", ICON_NGPCART},
      {"ngc", ICON_NGCCART},
      {"pce", ICON_PCECART},
      {"ws",  ICON_SVCART},
      {"wsc", ICON_SVCART},
      {"pc2", ICON_SVCART},
      {"fw",  ICON_UPDFILE},
      {"bmp", ICON_IMGFILE},
      {"jpg", ICON_IMGFILE},
      {"jpeg", ICON_IMGFILE},
    };
    for (unsigned i = 0; i < sizeof(exticon)/sizeof(exticon[0]); i++)
      if (!strcasecmp(exticon[i].ext, ext))
        return exticon[i].icon;
  }

  return ICON_BINFILE;
}

// Draws a text with the top of its 16 line cell at (x, y). The first "skip" columns are dropped,
// at most maxcols are drawn. Rows are clipped by font_row_mask (see clip_text).
static void put_text(volatile uint8_t *frame, const char *t, int x, int y, unsigned skip, unsigned maxcols) {
  if (tilemode)
    tl_text(t, x, y, skip, maxcols, font_row_mask, FT_COLOR);
  else
    draw_text_idx8_bus16_range(t, (uint8_t*)&frame[y * SCREEN_WIDTH + x], skip, maxcols, SCREEN_WIDTH, FT_COLOR);
}

// Measuring text means decoding every character, and the lists measure all their rows every
// frame. The results for the recent strings are kept (checked against the text itself, the
// pointer alone could be reused for another string).
typedef struct {
  const char *str;
  uint32_t hash;
  uint16_t width;      // Width of the whole string
  uint16_t capw;       // Room cap was measured for (0xFFFF: none)
  uint16_t cap;        // Bytes that fit in capw pixels
} t_measure_memo;

static t_measure_memo measure_memo[64] __attribute__((section(".ewram")));

ARM_CODE IWRAM_CODE NOINLINE
static uint32_t text_hash(const char *t) {
  uint32_t h = 2166136261U;
  while (*t)
    h = (h ^ (uint8_t)*t++) * 16777619U;
  return h;
}

// Width of the string, and (when it is wider than fitw) how many bytes fit in capw pixels.
static const t_measure_memo *measure_text(const char *t, unsigned fitw, unsigned capw) {
  const uint32_t h = text_hash(t);
  t_measure_memo *m = &measure_memo[(((uintptr_t)t >> 2) ^ h ^ (h >> 11)) & 63];
  if (m->str != t || m->hash != h) {
    m->str = t;
    m->hash = h;
    m->width = font_width(t);
    m->capw = 0xFFFF;
  }
  if (m->width > fitw && m->capw != capw) {
    m->cap = font_width_cap(t, capw);
    m->capw = capw;
  }
  return m;
}

// Draws text adding some support for overflow.
#define THREEDOTS_WIDTH  9
static void draw_text_ovf(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw) {
  clip_text((int)y);
  const int bx = x;
  const t_measure_memo *m = measure_text(t, maxw, MIN(maxw - THREEDOTS_WIDTH, 0xFFFEU));
  if (m->width <= maxw)
    put_text(frame, t, bx, y, 0, ~0U);
  else {
    char tmpbuf[256];
    unsigned numchars = m->cap;
    memcpy(tmpbuf, t, numchars);
    memcpy(&tmpbuf[numchars], "...", 4);
    put_text(frame, tmpbuf, bx, y, 0, ~0U);
  }
}

static void draw_text_leftovf(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw) {
  clip_text((int)y);
  const int bx = x;
  unsigned numchars = font_width_lcap(t, maxw - THREEDOTS_WIDTH);
  if (numchars) {
    put_text(frame, "...", bx, y, 0, ~0U);
    put_text(frame, &t[numchars], bx + THREEDOTS_WIDTH, y, 0, ~0U);
  } else {
    put_text(frame, t, bx, y, 0, ~0U);
  }
}

static void draw_text_ovf_rotate(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw, unsigned *franim) {
  clip_text((int)y);
  const int bx = x;
  unsigned twidth = measure_text(t, ~0U, 0)->width;
  if (twidth <= maxw)
    put_text(frame, t, bx, y, 0, ~0U);
  else {
    render_busy = true;      // The text keeps scrolling
    unsigned anim = *franim > ANIM_INITIAL_WAIT ? (*franim - ANIM_INITIAL_WAIT) >> 4 : 0;

    // Wrap around once the text end reaches the mid point aprox.
    char tmpbuf[540];
    strcpy(tmpbuf, t);
    strcat(tmpbuf, "      ");
    unsigned pixw = twidth + font_width("      ");
    if (anim > pixw)
      *franim = ANIM_INITIAL_WAIT + ((anim - pixw) << 4);
    strcat(tmpbuf, t);

    put_text(frame, tmpbuf, bx, y, anim, maxw);
  }
}

static void draw_box_outline(volatile uint8_t *frame, unsigned left, unsigned right, unsigned top, unsigned bottom, uint8_t color) {
  round_box(frame, left, right, top, bottom, color, -1);
}

static void draw_box_full(
  volatile uint8_t *frame, unsigned left, unsigned right, unsigned top, unsigned bottom,
  uint8_t outlinecolor, uint8_t bgcolor
) {
  round_box(frame, left, right, top, bottom, outlinecolor, bgcolor);
}

static void draw_button_box(
  volatile uint8_t *frame, unsigned left, unsigned right, unsigned top, unsigned bottom, bool selected
) {
  if (selected)
    draw_box_full(frame, left, right, top, bottom, FG_COLOR, HI_COLOR);
  else
    draw_box_outline(frame, left, right, top, bottom, FG_COLOR);
}


static void draw_rightj_text(const char *t, volatile uint8_t *frame, unsigned x, unsigned y) {
  clip_text((int)y);
  unsigned twidth = font_width(t);
  const int bx = x - twidth;
  put_text(frame, t, bx, y, 0, ~0U);
}

static void draw_central_text(const char *t, volatile uint8_t *frame, unsigned x, unsigned y) {
  clip_text((int)y);
  unsigned twidth = font_width(t);
  const int bx = x - twidth / 2;
  put_text(frame, t, bx, y, 0, ~0U);
}

static void draw_central_text_ovf(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw) {
  clip_text((int)y);
  unsigned twidth = font_width(t);
  if (twidth <= maxw) {
    const int bx = x - twidth / 2;
    put_text(frame, t, bx, y, 0, ~0U);
  } else {
    char tmpbuf[256];
    unsigned numchars = font_width_cap(t, maxw - THREEDOTS_WIDTH);
    memcpy(tmpbuf, t, numchars);
    memcpy(&tmpbuf[numchars], "...", 4);
    const int bx = x - maxw / 2;
    put_text(frame, tmpbuf, bx, y, 0, ~0U);
  }
}

// Number of lines draw_central_text_wrapped() takes for a text.
static unsigned wrapped_lines(const char *t, unsigned maxw) {
  unsigned n = 0;
  while (*t) {
    unsigned outw, cnt = font_width_cap_space(t, maxw, &outw);
    if (!cnt) {
      cnt = font_width_cap(t, maxw);
      if (!cnt)
        cnt = utf8_chlen(t);
    }
    if (cnt > 127)
      cnt = 127;
    t += cnt;
    while (*t == ' ')
      t++;
    n++;
  }
  return n;
}

static void draw_central_text_wrapped(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw) {
  while (*t) {
    char tmp[128];
    unsigned outw;
    clip_text((int)y);
    unsigned charcnt = font_width_cap_space(t, maxw, &outw);
    const bool nobreak = !charcnt;          // No space to break at (chinese): break anywhere
    if (nobreak) {
      charcnt = font_width_cap(t, maxw);
      if (!charcnt)
        charcnt = utf8_chlen(t);
    }
    if (charcnt > sizeof(tmp) - 1)
      charcnt = sizeof(tmp) - 1;

    memcpy(tmp, t, charcnt);
    tmp[charcnt] = 0;
    if (nobreak)
      outw = font_width(tmp);
    const int bx = x - outw / 2;
    put_text(frame, tmp, bx, y, 0, ~0U);

    t += charcnt;      // Advance text
    while (*t == ' ')
      t++;
    y += 16;           // Move down in the buffer
  }
}

// ---- Corner windows --------------------------------------------------------
// The pop-ups opened from the START menu are windows anchored to the bottom
// right corner of the 240x160 screen. All x coordinates/widths are even since
// we fill the frame buffer 16 bits at a time.
#define CW_LEFT     48                          // (old corner windows, still used for sizing)
#define CW_RIGHT    238
#define CW_TOP      34
#define CW_BOTTOM   158
#define CW_CX       144
#define CW_ROWH     14                          // Row pitch: 12 pixel high bars plus 2 pixels of gap
#define CW_ROWS     6                           // Visible rows
// System window (START): a row of tabs (settings groups, tools, info), the rows and a help bar.
// A small window in the bottom right corner (it pops up from there).
#define SYS_LEFT    48
#define SYS_CX      ((SYS_LEFT + CW_RIGHT) / 2)
#define SW_TOP      (CW_BOTTOM - 36 - CW_ROWS * CW_ROWH)
#define SW_TAB_Y    (SW_TOP + 2)
#define SW_TAB_H    14
#define SW_ROW0Y    (SW_TAB_Y + SW_TAB_H + 2)
#define SW_HELPY    (SW_ROW0Y + CW_ROWS * CW_ROWH + 2)
#define CW_ROW0Y    SW_ROW0Y                    // First row
#define CW_ROWW     (CW_RIGHT - SYS_LEFT - 8)   // Row width

static void fill_rect(volatile uint8_t *frame, unsigned x, unsigned y, unsigned w, unsigned h, uint8_t color) {
  if (tilemode) {
    const int y0 = MAX((int)y, clip_y0), y1 = MIN((int)(y + h), clip_y1);
    if (y1 > y0)
      tl_rect(x, x + w, y0, y1, color);
    return;
  }
  for (unsigned r = 0; r < h; r++) {
    const int yy = (int)(y + r);
    if (yy >= clip_y0 && yy < clip_y1)
      dma_memset16(&frame[(unsigned)yy * SCREEN_WIDTH + x], dup8(color), w / 2);
  }
}

// A rounded box (follows the clip rectangle): 2 pixel outline, optional filling.
static void box_clipped(volatile uint8_t *frame, unsigned left, unsigned right, int top, int bottom,
                        uint8_t outline, int fill /* -1: transparent */) {
  round_box(frame, left, right, top, bottom, outline, fill);
}

static void draw_rightj_ovf(const char *t, volatile uint8_t *frame, unsigned xr, unsigned y, unsigned maxw) {
  if (font_width(t) <= maxw)
    draw_rightj_text(t, frame, xr, y);
  else
    draw_text_ovf(t, frame, xr - maxw, y, maxw);
}

// ---- File lists ---------------------------------------------------------------------------------
#define LIST_SCROLL_W   8        // Space reserved on the right for the scroll bar (4 pixels wide)

static unsigned tabbar_end = 100;   // X where the page tabs end (set by render_tabbar)

// Draws one row: top is the Y of the row, inside tells if it is fully visible (sprites can not be clipped)
typedef void (*t_row_fn)(volatile uint8_t *frame, int idx, int top, bool sel, bool inside, unsigned sbw);

// ---- Cover art ----------------------------------------------------------------------------------
// A small picture of the selected game, looked up by the game code of the ROM header:
//   /.superfw/art/<1st char>/<2nd char>/<GAMECODE>.img (see tools/cover-convert.py for the format)
// The picture is loaded a few frames after the cursor stops. While the selected game has one, the
// list leaves room for it on the right, otherwise the list uses the whole width.
#define ART_MAX_W      72
#define ART_MAX_H      72
#define ART_MAX_COLORS 64
#define ART_PAL_BASE   96        // Palette entries used by the picture: 96 .. 96 + 63
#define ART_PAD         2        // Frame outline (the picture touches it, the corners are drawn over)
#define ART_BOX        (ART_MAX_W + 2 * ART_PAD)        // Frame around the picture
#define ART_PANEL_W    (ART_BOX + 4)                    // Room that is taken from the list

// Lives in the EWRAM image (IWRAM is full): the linker script puts the .ewram section there.
static uint8_t art_pix[ART_MAX_W * ART_MAX_H] __attribute__((aligned(4), section(".ewram")));
static struct {
  bool loaded;       // art_pix holds the picture of the selection "key"
  bool resolved;     // The selection "key" was looked up already (info is valid)
  bool isfile;       // The selection is a file (size is valid)
  bool hascode;      // It is a GBA ROM: game code and save type are valid
  char code[5];
  char label[6];     // Type of the file (shown if there is no picture at all)
  int8_t save;       // Save type (-1: unknown)
  uint8_t w, h;
  uint32_t size;
  uint32_t play;     // Play time (seconds, from the in-game menu)
  unsigned key;
  unsigned since;    // frame_count when the selection changed
} art;

static unsigned art_pixgen;     // Bumped when art_pix gets a new picture

// Frames the cursor has to rest on an entry before its cover is looked up (reading the card
// blocks the menu for a moment, doing it while scrolling would make the scrolling stutter).
#define ART_DELAY_FRAMES    6

// While the cover setting is on the panel is always there (so the list does not jump around)
static inline unsigned art_panel_w(void) {
  return ui_art ? ART_PANEL_W : 0;
}

static inline unsigned art_make_key(unsigned tab, int idx) {
  return (tab << 28) | ((art_gen & 0xFFF) << 16) | ((unsigned)idx & 0xFFFF);
}

// Release region of a GBA game: the last letter of the game code is the destination code.
static const char *art_region(char c) {
  switch (c) {
  case 'J': return "JPN";
  case 'E': return "USA";
  case 'P': case 'X': case 'Y': case 'Z': case 'V': case 'L': case 'M': return "EUR";
  case 'D': return "GER";
  case 'F': return "FRA";
  case 'S': return "ESP";
  case 'I': return "ITA";
  case 'K': return "KOR";
  case 'C': return "CHN";
  case 'T': return "TWN";
  case 'U': return "AUS";
  case 'H': return "NED";
  case 'A': return "ASI";
  case 'B': return "BRA";
  case 'N': return "CAN";
  case 'R': return "RUS";
  case 'W': return "SWE";
  case 'Q': return "DEN";
  case 'O': return "INT";
  }
  return "";
}

// ---- Tile mode sprites ---------------------------------------------------------------------------
// Pixel of an 8bpp sprite that is wt tiles wide (1D mapping).
#define SPR8_PIX(wt, x, y)   (((((y) >> 3) * (wt) + ((x) >> 3)) * 64) + ((y) & 7) * 8 + ((x) & 7))

// Draws the graphics of the bar and thumb sprites (OBJ VRAM below the icons, the bitmap mode uses
// that memory for its second frame) and reloads the icons.
// Selection bar row colors: a light top edge, lighter upper half, darker lower half and edge.
static unsigned bar_shade(int y, int h) {
  if (y == 0)
    return OPAL_BAR_HL;
  if (y == h - 1)
    return OPAL_BAR_4;
  static const uint8_t mid[4] = { OPAL_BAR_1, OPAL_BAR_2, OPAL_BAR, OPAL_BAR_3 };
  return mid[y * 4 / h];
}

static void tile_gfx_init(void) {
  uint8_t buf[512];
  const int h = LIST_ROWH;
  for (unsigned part = 0; part < 3; part++) {
    memset(buf, 0, sizeof(buf));
    for (int y = 0; y < h; y++) {
      const int d = MIN(y, h - 1 - y);
      const int ins = d < 4 ? round_inset[d] : 0;
      for (int x = 0; x < 32; x++)
        if (part == 1 || (part == 0 && x >= ins) || (part == 2 && x < 32 - ins))
          buf[SPR8_PIX(4, x, y)] = bar_shade(y, h);
    }
    dma_memcpy16(&OBJ_LO_TILES[(SPR_BAR_L + part * 16) * 32], buf, 512 / 2);
  }
  memset(buf, 0, 64);
  for (unsigned y = 0; y < 8; y++)
    for (unsigned x = 0; x < 4; x++)
      buf[SPR8_PIX(1, x, y)] = OPAL_THUMB;
  dma_memcpy16(&OBJ_LO_TILES[SPR_THUMB * 32], buf, 64 / 2);
  art_spr_gen = ~0U;

  dma_memcpy16(MEM_VRAM_OBJS, icons_img, sizeof(icons_img) / 2);
  dma_memset16(&MEM_VRAM_OBJS[63 * 256], dup8(SEL_COLOR), 256 / 2);
}

// The list selection bar: 32x16 pieces (left end, middle ones, right end), behind the list texts.
static void spr_bar(int x, int y, int w) {
  const unsigned a0 = ((unsigned)y & 0xFF) | 0x2000 | 0x4000;   // 8bpp, wide shape
  const unsigned pr = 3 << 10;                                    // Behind the list layer
  tobj_add(a0, ((unsigned)(x + w - 32) & 0x1FF) | 0x8000, SPR_BAR_R | pr);
  tobj_add(a0, ((unsigned)x & 0x1FF) | 0x8000, SPR_BAR_L | pr);
  for (int bx = x + 32; bx < x + w - 32; bx += 32)
    tobj_add(a0, ((unsigned)MIN(bx, x + w - 64) & 0x1FF) | 0x8000, SPR_BAR_M | pr);
}

// A thumb of a scroll bar (4 pixels wide), made of 8x8 pieces.
static void spr_thumb(int x, int y, int h) {
  for (int k = 0; k < h; k += 8) {
    const int yy = MIN(y + k, y + h - 8);
    tobj_add(((unsigned)yy & 0xFF) | 0x2000, (unsigned)x & 0x1FF, SPR_THUMB | (2 << 10));
  }
}

// The cover picture as 32x32 sprites (the tiles only have 16 colors).
static void art_sprites(int ox, int oy) {
  const unsigned nx = (art.w + 31) / 32, ny = (art.h + 31) / 32;
  if (art_spr_gen != art_pixgen) {
    art_spr_gen = art_pixgen;
    uint8_t buf[1024];
    for (unsigned sy = 0; sy < ny; sy++)
      for (unsigned sx = 0; sx < nx; sx++) {
        memset(buf, 0, sizeof(buf));
        for (unsigned y = 0; y < 32 && sy * 32 + y < art.h; y++)
          for (unsigned x = 0; x < 32 && sx * 32 + x < art.w; x++) {
            const uint8_t v = art_pix[(sy * 32 + y) * art.w + sx * 32 + x];
            buf[SPR8_PIX(4, x, y)] = v == BG_COLOR ? 0 : v;
          }
        dma_memcpy16(&OBJ_LO_TILES[(SPR_ART + (sy * 3 + sx) * 32) * 32], buf, sizeof(buf) / 2);
      }
    for (unsigned i = 0; i < ART_MAX_COLORS; i++)
      MEM_PALETTE[256 + ART_PAL_BASE + i] = MEM_PALETTE[ART_PAL_BASE + i];
  }
  for (unsigned sy = 0; sy < ny; sy++)
    for (unsigned sx = 0; sx < nx; sx++)
      tobj_add(((unsigned)(oy + sy * 32) & 0xFF) | 0x2000, ((unsigned)(ox + sx * 32) & 0x1FF) | 0x8000,
               (SPR_ART + (sy * 3 + sx) * 32) | (2 << 10));
}

static void art_draw(volatile uint8_t *frame, unsigned key) {
  const int bx = SCREEN_WIDTH - ART_BOX - 2;
  const int by = LIST_Y0 + 2;
  round_box(frame, bx, bx + ART_BOX, by, by + ART_BOX, FG_COLOR, BG_COLOR);

  // The picture of the previous selection stays until the new one is found (never an empty panel)
  if (art.loaded && tilemode)
    art_sprites(bx + ART_PAD + (((ART_MAX_W - art.w) / 2) & ~1), by + ART_PAD + (ART_MAX_H - art.h) / 2);
  else if (art.loaded) {
    const int ox = bx + ART_PAD + (((ART_MAX_W - art.w) / 2) & ~1);
    const int oy = by + ART_PAD + (ART_MAX_H - art.h) / 2;
    for (unsigned r = 0; r < art.h; r++)
      dma_memcpy16(&frame[(oy + r) * SCREEN_WIDTH + ox], &art_pix[r * art.w], art.w / 2);
    round_box(frame, bx, bx + ART_BOX, by, by + ART_BOX, FG_COLOR, -1);   // Rounded corners over it
  }
  if (!art.resolved || art.key != key)
    return;
  if (!art.loaded)
    draw_central_text(art.label, frame, bx + ART_BOX / 2, by + ART_BOX / 2 - 8);

  // Some information about the game below the picture: size and play time, game code and region,
  // save type
  if (art.isfile) {
    char tmp[24], pt[16];
    int y = by + ART_BOX + 2;
    human_size(tmp, sizeof(tmp), art.size);
    pt[0] = 0;
    if (art.play)
      npf_snprintf(pt, sizeof(pt), "%luh%02lum", (unsigned long)(art.play / 3600), (unsigned long)((art.play / 60) % 60));
    const unsigned pw = font_width(pt);
    draw_text_ovf(tmp, frame, bx + 2, y, ART_BOX - 2 - (pw ? pw + 2 : 0));
    if (pw)
      draw_rightj_text(pt, frame, bx + ART_BOX - 2, y);
    if (art.hascode) {
      // Region (from the last letter of the game code) at the right of the code
      y += LIST_ROWH;
      const char *region = art_region(art.code[3]);
      const unsigned rw = font_width(region);
      draw_text_ovf(art.code, frame, bx + 2, y, ART_BOX - 2 - (rw ? rw + 2 : 0));
      if (rw)
        draw_rightj_text(region, frame, bx + ART_BOX - 2, y);
      y += LIST_ROWH;
      static const uint16_t stype[] = {
        MSG_SAVETYPE_NONE, MSG_SAVETYPE_SRAM, MSG_SAVETYPE_EEPROM,
        MSG_SAVETYPE_EEPROM, MSG_SAVETYPE_FLASH, MSG_SAVETYPE_FLASH,
      };
      draw_text_ovf(art.save >= 0 && art.save < 6 ? msgs[lang_id][stype[art.save]] : "?",
                    frame, bx + 2, y, ART_BOX - 2);
    }
  }
}

// Renders the visible rows of a list, with a selection bar that glides to the selected row and
// rows that glide when the list scrolls.
static void render_list(volatile uint8_t *frame, unsigned tab, int selector, int seloff, int total, t_row_fn rowfn) {
  static unsigned last_tab = 0xFF;
  const int rh16 = LIST_ROWH * 16;
  const int rows = lay.rows;
  const int list_bot = LIST_Y0 + rows * LIST_ROWH;
  const unsigned sbw = total > rows ? LIST_SCROLL_W : 0;
  const unsigned pw = art_panel_w();             // Room taken by the cover panel

  if (!listanim[tab].valid || tab != last_tab) {
    anim_snap(&listanim[tab].sel, selector * rh16);
    anim_snap(&listanim[tab].scr, seloff * rh16);
    listanim[tab].valid = true;
  } else {
    anim_to(&listanim[tab].sel, selector * rh16);
    anim_to(&listanim[tab].scr, seloff * rh16);
    anim_step(&listanim[tab].sel);
    anim_step(&listanim[tab].scr);
  }
  last_tab = tab;

  const int scr16 = listanim[tab].scr.cur;
  const int base = scr16 / rh16;                 // First (maybe partially) visible entry
  const int frac = (scr16 % rh16) / 16;          // Pixels the list is scrolled up by

  if (tilemode) {
    // The rows are drawn where they are in the list (they never move there), the list layer scrolls.
    // The selection bar and the scroll thumb are sprites: animating them draws nothing.
    list_on = true;
    list_sp = scr16 / 16;
    list_vy0 = LIST_Y0;
    list_vy1 = list_bot;
    list_vx1 = SCREEN_WIDTH - pw;

    int sy = LIST_Y0 + (listanim[tab].sel.cur - scr16) / 16;
    sy = MAX(sy, LIST_Y0);
    sy = MIN(sy, list_bot - LIST_ROWH);
    spr_bar(2 + list_dx, sy, SCREEN_WIDTH - 2 - sbw - pw - MAX(list_dx, 0));

    const int c0 = clip_y0, c1 = clip_y1;
    clip_y0 = -0x40000000;
    clip_y1 = 0x40000000;
    tl_layer(TL_LIST);
    #ifdef EMU_SD
    int pt0 = tl_prof_lines();
    #endif
    for (int k = 0; k <= rows; k++) {
      const int idx = list_sp / LIST_ROWH + k;
      if (idx >= total)
        break;
      rowfn(frame, idx, LIST_Y0 + idx * LIST_ROWH, idx == selector, true, sbw + pw);
    }
    #ifdef EMU_SD
    TL_PROF(6, pt0);
    pt0 = tl_prof_lines();
    #endif
    tl_layer(TL_PAGE);
    clip_y0 = c0;
    clip_y1 = c1;

    if (pw)
      art_draw(frame, art_make_key(tab, selector));
    #ifdef EMU_SD
    #endif

    if (sbw) {
      const int track = rows * LIST_ROWH;
      const int th = MAX(8, track * rows / total);
      const int maxscr16 = (total - rows) * rh16;
      int pos = maxscr16 > 0 ? (track - th) * scr16 / maxscr16 : 0;
      pos = MIN(MAX(pos, 0), track - th);
      fill_rect(frame, SCREEN_WIDTH - 6 - pw, LIST_Y0, 4, track, FG_COLOR);
      spr_thumb(SCREEN_WIDTH - 6 - pw, LIST_Y0 + pos, th);
    }
    return;
  }

  // Selection bar (behind the texts)
  int sy = LIST_Y0 + (listanim[tab].sel.cur - scr16) / 16;
  if (sy < LIST_Y0)
    sy = LIST_Y0;
  if (sy > list_bot - LIST_ROWH)
    sy = list_bot - LIST_ROWH;
  clip_y0 = LIST_Y0;
  clip_y1 = list_bot;
  round_fill(frame, 2, sy, SCREEN_WIDTH - 2 - sbw - pw, LIST_ROWH, SEL_COLOR, false);

  for (int k = 0; k <= rows; k++) {
    const int idx = base + k;
    if (idx >= total)
      break;
    const int top = LIST_Y0 + k * LIST_ROWH - frac;
    rowfn(frame, idx, top, idx == selector, top >= LIST_Y0 && top + LIST_ROWH <= list_bot, sbw + pw);
  }
  clip_y0 = 0;
  clip_y1 = SCREEN_HEIGHT;

  if (pw)
    art_draw(frame, art_make_key(tab, selector));

  // Scroll bar
  if (sbw) {
    const int track = rows * LIST_ROWH;
    int th = track * rows / total;
    if (th < 8)
      th = 8;
    const int maxscr16 = (total - rows) * rh16;
    int pos = maxscr16 > 0 ? (track - th) * scr16 / maxscr16 : 0;
    if (pos < 0)
      pos = 0;
    if (pos > track - th)
      pos = track - th;
    fill_rect(frame, SCREEN_WIDTH - 6 - pw, LIST_Y0, 4, track, FG_COLOR);
    fill_rect(frame, SCREEN_WIDTH - 6 - pw, LIST_Y0 + pos, 4, th, HI_COLOR);
  }
}

static void recent_row(volatile uint8_t *frame, int idx, int top, bool sel, bool inside, unsigned sbw) {
  t_rentry *e = &sdr_state->rentries[idx];
  char *fn = &e->fpath[e->fname_offset];
  const int ty = top - lay.cell_dy;
  if (inside)
    render_icon(2, ty, guessicon(fn));
  if (sel)
    draw_text_ovf_rotate(fn, frame, 20, ty, SCREEN_WIDTH - 24 - sbw, &smenu.anim_state);
  else
    draw_text_ovf(fn, frame, 20, ty, SCREEN_WIDTH - 24 - sbw);
}

static void browser_row(volatile uint8_t *frame, int idx, int top, bool sel, bool inside, unsigned sbw) {
  char szstr[16] = {0};
  t_centry *e = sdr_state->filefilter[idx];
  const int ty = top - lay.cell_dy;

  unsigned iconidx = ishidden(e)        ? ((e->attr & AM_DIR) ? ICON_HFOLDER : ICON_HFILE) :
                     (e->attr & AM_DIR) ? ICON_FOLDER :
                     guessicon(e->fname);
  if (inside)
    render_icon(2, ty, iconidx);

  if (!(e->attr & AM_DIR) && !art_panel_w()) {      // (the panel shows the size)
    human_size(szstr, sizeof(szstr), e->filesize);
    draw_rightj_text(szstr, frame, SCREEN_WIDTH - 2 - sbw, ty);
  }

  // Animate the row entries if they are too long!
  if (sel)
    draw_text_ovf_rotate(e->fname, frame, 20, ty, SCREEN_WIDTH - 26 - sbw - font_width(szstr), &smenu.anim_state);
  else
    draw_text_ovf(e->fname, frame, 20, ty, SCREEN_WIDTH - 26 - sbw - font_width(szstr));
}

#ifdef SUPPORT_NORGAMES
static void nor_row(volatile uint8_t *frame, int idx, int top, bool sel, bool inside, unsigned sbw) {
  const t_flash_game_entry *e = &sdr_state->nordata.games[idx];
  const int ty = top - lay.cell_dy;
  if (inside)
    render_icon(2, ty, ICON_GBACART);

  char szstr[16] = {0};
  if (!art_panel_w()) {
    human_size(szstr, sizeof(szstr), e->numblks * NOR_BLOCK_SIZE);
    draw_rightj_text(szstr, frame, SCREEN_WIDTH - 2 - sbw, ty);
  }

  const char *romname = &e->game_name[e->bnoffset];
  if (sel)
    draw_text_ovf_rotate(romname, frame, 20, ty, SCREEN_WIDTH - 26 - sbw - font_width(szstr), &smenu.anim_state);
  else
    draw_text_ovf(romname, frame, 20, ty, SCREEN_WIDTH - 26 - sbw - font_width(szstr));
}
#endif

// A (drawn) folder and two lines of text, for lists without entries.
static void draw_empty_state(volatile uint8_t *frame, const char *line1, const char *line2) {
  const unsigned cx = SCREEN_WIDTH / 2;
  fill_rect(frame, cx - 16, 44, 14, 6, FG_COLOR);
  fill_rect(frame, cx - 16, 48, 32, 24, FG_COLOR);
  fill_rect(frame, cx - 16, 56, 32, 16, HI_COLOR);
  draw_central_text_ovf(line1, frame, cx, 78, SCREEN_WIDTH - 24);
  draw_central_text_ovf(line2, frame, cx, 94, SCREEN_WIDTH - 24);
}

// Bottom bar: the key hints, starting at the left.
static void render_list_footer(volatile uint8_t *frame, unsigned hint_msg) {
  if (tilemode && tl_cur_layer() == TL_PAGE) {
    tl_grad(0, SCREEN_WIDTH, LIST_FOOTER_Y, LIST_FOOTER_Y + 1, TL_NIB_EDGE, 1);
    tl_grad(0, SCREEN_WIDTH, LIST_FOOTER_Y + 1, LIST_FOOTER_Y + LIST_FOOTER_H, TL_NIB_GLOSS, 4);
  } else
    fill_rect(frame, 0, LIST_FOOTER_Y, SCREEN_WIDTH, LIST_FOOTER_H, FG_COLOR);
  draw_text_ovf(msgs[lang_id][hint_msg], frame, 4, LIST_FOOTER_TXT_Y, SCREEN_WIDTH - 8);
}

// Top bar, right of the tabs: some text (path, NOR usage) that gets all the room that is left.
static void render_topbar_info(volatile uint8_t *frame, const char *left) {
  if (left) {
    const unsigned x0 = tabbar_end + 6;
    if (SCREEN_WIDTH > x0 + 28)
      draw_text_leftovf(left, frame, x0, 0, SCREEN_WIDTH - 4 - x0);
  }
}

void render_recent(volatile uint8_t *frame) {
  const int total = smenu.recent.maxentries;
  char dir[MAX_FN_LEN];
  const char *where = NULL;

  if (!total)
    draw_empty_state(frame, msgs[lang_id][MSG_EMPTY_RECENT], msgs[lang_id][MSG_EMPTY_H_RECENT]);
  else {
    render_list(frame, MENUTAB_RECENT, smenu.recent.selector, smenu.recent.seloff, total, recent_row);

    // Where the selected game lives (the list only shows the file names)
    if (smenu.recent.selector >= 0 && smenu.recent.selector < total) {
      const t_rentry *e = &sdr_state->rentries[smenu.recent.selector];
      #ifdef SUPPORT_NORGAMES
      if (e->flags & FLAG_RECENT_NOR)
        where = "NOR";
      else
      #endif
      {
        unsigned n = MIN((unsigned)e->fname_offset, (unsigned)sizeof(dir) - 1);
        memcpy(dir, e->fpath, n);
        dir[n] = 0;
        where = dir;
      }
    }
  }
  render_list_footer(frame, MSG_HINT_RECENT);
  render_topbar_info(frame, where);
}

#ifdef SUPPORT_NORGAMES
void render_flashbrowser(volatile uint8_t *frame) {
  const int total = smenu.fbrowser.maxentries;

  if (!total)
    draw_empty_state(frame, msgs[lang_id][MSG_NOR_EMPTY], msgs[lang_id][MSG_EMPTY_H_NOR]);
  else
    render_list(frame, MENUTAB_NORBROWSE, smenu.fbrowser.selector, smenu.fbrowser.seloff, total, nor_row);
  render_list_footer(frame, MSG_HINT_NOR);

  char tmp[40], tmp1[16], tmp2[16];
  human_size(tmp1, sizeof(tmp1), smenu.fbrowser.usedblks * NOR_BLOCK_SIZE);
  human_size(tmp2, sizeof(tmp2), NOR_GAMEBLOCK_COUNT * NOR_BLOCK_SIZE);
  npf_snprintf(tmp, sizeof(tmp), "NOR %s/%s", tmp1, tmp2);
  render_topbar_info(frame, tmp);
}
#endif

void render_browser(volatile uint8_t *frame) {
  const int total = smenu.browser.dispentries;

  if (!total)
    draw_empty_state(frame, msgs[lang_id][MSG_BROW_EMPTY], msgs[lang_id][MSG_EMPTY_H_DIR]);
  else
    render_list(frame, MENUTAB_ROMBROWSE, smenu.browser.selector, smenu.browser.seloff, total, browser_row);
  render_list_footer(frame, MSG_HINT_BROWSE);
  render_topbar_info(frame, smenu.browser.cpath);
}

// Windows of the firmware flashing, save file and RTC pop-ups (on top of the page).
#define FW_L        20
#define FW_R        220
#define FW_T        40
#define FW_B        (FW_T + 96)
#define SV_L        30
#define SV_R        210
#define SV_T        34
#define SV_B        (SV_T + 108)
#define RT_L        40
#define RT_R        200
#define RT_T        50
#define RT_B        (RT_T + 78)

SIZE_OPT void render_fw_flash_popup(volatile uint8_t *frame) {
  box_clipped(frame, FW_L, FW_R, FW_T, FW_B, FG_COLOR, BG_COLOR);

  draw_central_text(msgs[lang_id][MSG_FWUPD_MENU], frame, 120, FW_T + 6);

  draw_box_outline(frame, FW_L + 10, FW_R - 10, FW_T + 26, FW_T + 50, FG_COLOR);
  if (spop.p.update.issfw) {
    char tmp[32];
    npf_snprintf(tmp, sizeof(tmp), "SuperFW (ver %lu.%lu)",
                 spop.p.update.superfw_ver >> 16,
                 spop.p.update.superfw_ver & 0xFFFF);
    draw_central_text(tmp, frame, 120, FW_T + 30);
  } else {
    draw_central_text(msgs[lang_id][MSG_FWUPD_UNK], frame, 120, FW_T + 30);
  }

  const char *smsg[] = {
    msgs[lang_id][MSG_FWUPD_GO],
    msgs[lang_id][MSG_FWUPD_LOADING],
    msgs[lang_id][MSG_FWUPD_CHECKING],
    msgs[lang_id][MSG_FWUPD_ERASING],
    msgs[lang_id][MSG_FWUPD_PROGRAM],
  };

  draw_central_text(smsg[spop.p.update.curr_state], frame, 120, FW_T + 66);
}

SIZE_OPT void render_sav_menu_popup(volatile uint8_t *frame) {
  box_clipped(frame, SV_L, SV_R, SV_T, SV_B, FG_COLOR, BG_COLOR);

  for (unsigned i = 0; i < 4; i++) {
    const int y = SV_T + 8 + 24 * i;
    draw_button_box(frame, SV_L + 10, SV_R - 10, y, y + 20, spop.selector == i);
    draw_central_text(msgs[lang_id][i < 3 ? MSG_SAVOPT_OPT0 + i : MSG_CANCEL], frame, 120, y + 2);
  }
}

static t_glide ptab_x, ptab_w;                   // The current tab of the pop-up windows

// Tabs on top of a game pop-up (L/R switch them), styled like the START window: the current tab has
// the color of the page below it and glides when it changes.
SIZE_OPT static void popup_tabs(volatile uint8_t *frame, unsigned cur, const uint16_t *tabs, unsigned n) {
  unsigned w[3], px[3], sum = 0;
  for (unsigned i = 0; i < n; i++) {
    w[i] = (font_width(msgs[lang_id][tabs[i]]) + 8 + 1) & ~1U;
    sum += w[i];
  }
  const unsigned avail = GP_R - GP_L - 8 - 2 * (n - 1);
  if (sum > avail)
    for (unsigned i = 0; i < n; i++)
      w[i] = MAX(12U, (w[i] * avail / sum) & ~1U);
  unsigned x = GP_L + 4;
  for (unsigned i = 0; i < n; i++) {
    px[i] = x;
    x += w[i] + 2;
  }
  const int key = spop.pop_num << 8;
  const int hx = glide(&ptab_x, key, px[cur]), hw = glide(&ptab_w, key, w[cur]);
  fill_rect(frame, GP_L + 2, GP_T + 2, GP_R - GP_L - 4, 16, FG_COLOR);
  round_fill(frame, hx & ~1, GP_T + 4, hw & ~1, 14, BG_COLOR, true);
  for (unsigned i = 0; i < n; i++)
    draw_text_ovf(msgs[lang_id][tabs[i]], frame, px[i] + 4, GP_T + 2, w[i] - 4);
  // The page below the tabs slides (pane_end() when the pop-up has been drawn)
  pane_begin(pane_slide(&pop_pane, spop.pop_num << 8 | cur), GP_L + 2, GP_R - 2);
}

SIZE_OPT static void render_gbarom_info(volatile uint8_t *frame, const char *dispname,
                               bool issf, const char *gcode, uint8_t ver, int save_type) {
  char tmp[64];

  const char *romname = file_basename(dispname);
  unsigned twidth = font_width(romname);
  if (twidth > GP_TW)
    draw_text_ovf_rotate(romname, frame, GP_LX, GP_T + 22, GP_TW, &spop.anim);
  else
    draw_central_text_ovf(romname, frame, SCREEN_WIDTH/2, GP_T + 22, GP_TW);

  npf_snprintf(tmp, sizeof(tmp), msgs[lang_id][MSG_LOADINFO_GAME], gcode, ver);
  draw_central_text_ovf(tmp, frame, SCREEN_WIDTH/2, GP_T + 42, GP_TW);

  if (save_type < 0)
    draw_central_text_ovf(msgs[lang_id][MSG_LOADINFO_UNKW], frame, SCREEN_WIDTH/2, GP_T + 60, GP_TW);
  else if (issf)
    draw_central_text_ovf("SuperFW firmware", frame, SCREEN_WIDTH/2, GP_T + 60, GP_TW);
  else {
    const char *stype[] = {
      msgs[lang_id][MSG_SAVETYPE_NONE],       // SaveTypeNone
      msgs[lang_id][MSG_SAVETYPE_SRAM],       // SaveTypeSRAM
      msgs[lang_id][MSG_SAVETYPE_EEPROM],     // SaveTypeEEPROM4K
      msgs[lang_id][MSG_SAVETYPE_EEPROM],     // SaveTypeEEPROM64K
      msgs[lang_id][MSG_SAVETYPE_FLASH],      // SaveTypeFlash512K
      msgs[lang_id][MSG_SAVETYPE_FLASH],      // SaveTypeFlash1024K
    };
    const char *ssize[] = {
      "0KB",       // SaveTypeNone
      "32KB",      // SaveTypeSRAM
      "0.5KB",     // SaveTypeEEPROM4K
      "8KB",       // SaveTypeEEPROM64K
      "64KB",      // SaveTypeFlash512K
      "128KB",     // SaveTypeFlash1024K
    };

    npf_snprintf(tmp, sizeof(tmp), msgs[lang_id][MSG_LOADINFO_SAVE], stype[save_type], ssize[save_type]);
    draw_central_text_ovf(tmp, frame, SCREEN_WIDTH/2, GP_T + 60, GP_TW);
  }

  draw_box_full(frame, GP_L + 10, GP_R - 10, GP_T + 82, GP_T + 102, FG_COLOR, HI_COLOR);
}

SIZE_OPT static const char *render_gbarom_patching(volatile uint8_t *frame, const t_load_gba_info *info, int selector) {
  draw_text_ovf(msgs[lang_id][MSG_DEFS_PATCH], frame, GP_LX, GP_ROW(0), GP_LW);
  draw_central_text(msgs[lang_id][MSG_PATCH_TYPE0 + info->patch_type], frame, GP_VX - 8, GP_ROW(0));
  draw_text_ovf(msgs[lang_id][MSG_LOADER_SAVET], frame, GP_LX, GP_ROW(1), GP_LW);
  draw_central_text(msgs[lang_id][MSG_LOADER_ST0 + (info->use_dsaving ? 0 : 1)], frame, GP_VX, GP_ROW(1));
  draw_text_ovf(msgs[lang_id][MSG_LOADER_MENU], frame, GP_LX, GP_ROW(2), GP_LW);
  draw_central_text(msgs[lang_id][info->ingame_menu_enabled ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED], frame, GP_VX, GP_ROW(2));
  draw_text_ovf(msgs[lang_id][MSG_LOADER_RTCE], frame, GP_LX, GP_ROW(3), GP_LW);
  draw_central_text(msgs[lang_id][info->rtc_patch_enabled ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED], frame, GP_VX, GP_ROW(3));

  draw_text_ovf(msgs[lang_id][MSG_LOADER_PTCH], frame, GP_LX, GP_ROW(4), GP_LW);
  draw_box_outline(frame, GP_VX - 20, GP_VX + 20, GP_ROW(4) - 1, GP_ROW(4) + 17, FG_COLOR);
  draw_central_text("▸", frame, GP_VX, GP_ROW(4));

  return (selector == GBALoadPatch) ? msgs[lang_id][MSG_PATCH_TYPE_I0 + info->patch_type] :
         (selector == GBASavePatch) ? msgs[lang_id][MSG_LOADER_ST_I0 + (info->use_dsaving ? 0 : 1)] :
         (selector == GBAInGameMen) ? msgs[lang_id][MSG_INGAME_I] :
         (selector == GBARTCPatch)  ? msgs[lang_id][MSG_PATCHRTC_I] :
         (selector == GBAPatchGen)  ? msgs[lang_id][MSG_PATCHE_I] : NULL;
}

SIZE_OPT static const char *render_gbarom_loading(volatile uint8_t *frame, const t_load_gba_lcfg *data, bool rtc_patching, int selector) {
  char tmp[64];
  draw_text_ovf(msgs[lang_id][MSG_LOADER_LOADP], frame, GP_LX, GP_ROW(0), GP_LW);
  draw_central_text(msgs[lang_id][MSG_LOADER_LOADP0 + data->sram_load_type], frame, GP_VX, GP_ROW(0));
  draw_text_ovf(msgs[lang_id][MSG_LOADER_SAVEP], frame, GP_LX, GP_ROW(1), GP_LW);
  draw_central_text(msgs[lang_id][MSG_LOADER_SAVEP0 + data->sram_save_type], frame, GP_VX, GP_ROW(1));
  draw_text_ovf(msgs[lang_id][MSG_DEF_RTCVAL], frame, GP_LX, GP_ROW(2), GP_LW);
  if (rtc_patching) {
    t_dec_date d;
    timestamp2date(data->rtcval, &d);
    npf_snprintf(tmp, sizeof(tmp), "20%02d/%02d/%02d %02d:%02d",
      d.year, d.month, d.day, d.hour, d.min);
    draw_central_text(tmp, frame, GP_VX, GP_ROW(2));
  }
  else
    draw_central_text("-", frame, GP_VX, GP_ROW(2));
  draw_text_ovf(msgs[lang_id][MSG_SETT_LDCHT], frame, GP_LX, GP_ROW(3), GP_LW);
  draw_central_text(msgs[lang_id][data->use_cheats ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED], frame, GP_VX, GP_ROW(3));

  draw_box_outline(frame, GP_VX - 20, GP_VX + 20, GP_ROW(4) - 1, GP_ROW(4) + 17, FG_COLOR);
  draw_text_ovf(msgs[lang_id][MSG_SETT_REMEMB], frame, GP_LX, GP_ROW(4), GP_LW);
  render_icon(GP_VX - 8, GP_ROW(4), ICON_DISK);

  return (selector == GBALdSetLoadP) ? msgs[lang_id][MSG_LOADER_LOADP_I0 + data->sram_load_type] :
         (selector == GBALdSetSaveP) ? msgs[lang_id][MSG_LOADER_SAVEP_I0 + data->sram_save_type] :
         (selector == GBALdSetCheats && !enable_cheats) ? msgs[lang_id][MSG_CHEATSDIS_I] :
         (selector == GBALdSetCheats && !data->cheats_found) ? msgs[lang_id][MSG_CHEATSNOA_I] :
         (selector == GBALdRemember) ? msgs[lang_id][MSG_REMEMB_I] : NULL;
}

SIZE_OPT void render_gba_load_popup(volatile uint8_t *frame) {
  box_clipped(frame, GP_L, GP_R, GP_T, GP_B, FG_COLOR, BG_COLOR);

  const t_load_gba_info *info = &spop.p.load.i;
  const t_patch *p = get_game_patch(info);
  const char *ht = NULL;
  static const uint16_t tabs[] = { MSG_GBALOAD_MINFO, MSG_GBALOAD_OPTS, MSG_GBALOAD_MPATCH };
  popup_tabs(frame, spop.submenu, tabs, 3);
  if (spop.submenu != GbaLoadPopInfo)
    popup_selbar(frame, spop.selector);
  switch (spop.submenu) {
  case GbaLoadPopInfo:
    render_gbarom_info(frame, info->romfn, is_superfw(&info->romh), info->gcode,
                       info->romh.version, p ? p->save_mode : -1);
    draw_central_text(msgs[lang_id][MSG_LOAD_GBA], frame, SCREEN_WIDTH / 2, GP_T + 84);
    break;
  case GbaLoadPopLoadS:
    ht = render_gbarom_loading(frame, &spop.p.load.l, info->rtc_patch_enabled, spop.selector);
    break;
  case GbaLoadPopPatch:
    ht = render_gbarom_patching(frame, &spop.p.load.i, spop.selector);
    break;
  };

  // Show some help if necessary
  if (ht) {
    unsigned twidth = font_width(ht);
    if (twidth > GP_TW)
      draw_text_ovf_rotate(ht, frame, GP_LX, GP_HELP, GP_TW, &spop.anim);
    else
      draw_central_text_ovf(ht, frame, SCREEN_WIDTH/2, GP_HELP, GP_TW);
  }

}

// File management window (SELECT in the file browser): a small window on top of the list with
// the file name and the options.
#define FM_W        164
#define FM_L        ((SCREEN_WIDTH - FM_W) / 2)
#define FM_T        44
#define FM_B(n)     (FM_T + 26 + (n) * CW_ROWH)

// Options of the window: "write to NOR" is only for GBA ROMs (the other systems run through emulators
// loaded from the SD card), "convert to UTF-8" only for .txt files (read from the SD card too).
static unsigned filemgr_list(uint8_t *o) {
  const t_centry *e = sdr_state->filefilter[smenu.browser.selector];
  const char *ext = find_extension(e->fname);
  const bool file = !(e->attr & AM_DIR) && ext;
  unsigned n = 0;
  o[n++] = FiMgrDelete;
  o[n++] = FiMgrHide;
  #ifdef SUPPORT_NORGAMES
  if (file && (!strcasecmp(ext, "gba") || !strcasecmp(ext, "agb")))
    o[n++] = FiMgrWriteNOR;
  #endif
  if (file && !strcasecmp(ext, "txt"))
    o[n++] = FiMgrToUTF8;
  return n;
}

static unsigned filemgr_rows(void) {
  uint8_t o[FiMgrCNT];
  return filemgr_list(o);
}

// Option (FiMgr*) of a row of the window.
static unsigned filemgr_opt(unsigned row) {
  uint8_t o[FiMgrCNT];
  filemgr_list(o);
  return o[row];
}

SIZE_OPT void render_filemgr(volatile uint8_t *frame) {
  t_centry *e = sdr_state->filefilter[smenu.browser.selector];
  const char *bn = file_basename(e->fname);
  const unsigned rows = filemgr_rows();

  box_clipped(frame, FM_L, FM_L + FM_W, FM_T, FM_B(rows), FG_COLOR, BG_COLOR);
  // File name on top (scrolls if it is long), a line below it
  if (font_width(bn) > FM_W - 16)
    draw_text_ovf_rotate(bn, frame, FM_L + 8, FM_T + 3, FM_W - 16, &spop.anim);
  else
    draw_central_text(bn, frame, SCREEN_WIDTH / 2, FM_T + 3);
  fill_rect(frame, FM_L + 6, FM_T + 19, FM_W - 12, 2, FG_COLOR);

  const uint16_t opts[FiMgrCNT] = {
    [FiMgrDelete] = MSG_FMGR_DEL,
    [FiMgrHide] = (e->attr & AM_HID) ? MSG_FMGR_UNHIDE : MSG_FMGR_HIDE,
    #ifdef SUPPORT_NORGAMES
    [FiMgrWriteNOR] = MSG_NOR_WRITE,
    #endif
    [FiMgrToUTF8] = MSG_FMGR_TOUTF8,
  };
  const int by = glide(&win_bar, spop.pop_num << 8, FM_T + 24 + spop.selector * CW_ROWH);
  round_fill(frame, FM_L + 4, by, FM_W - 8, CW_ROWH - 2, HI_COLOR, false);
  for (unsigned i = 0; i < rows; i++) {
    const int y = FM_T + 24 + i * CW_ROWH;
    draw_central_text_ovf(msgs[lang_id][opts[filemgr_opt(i)]], frame, SCREEN_WIDTH / 2, y - 2, FM_W - 16);
  }
}


#ifdef SUPPORT_NORGAMES
SIZE_OPT void render_gba_norwrite(volatile uint8_t *frame) {
  box_clipped(frame, GP_L, GP_R, GP_T, GP_B, FG_COLOR, BG_COLOR);

  static const uint16_t tabs[] = { MSG_GBALOAD_MINFO, MSG_GBALOAD_MPATCH };
  popup_tabs(frame, spop.submenu, tabs, 2);
  if (spop.submenu == GbaLoadPopInfo) {
    const t_load_gba_info *info = &spop.p.norwr.i;
    const t_patch *p = get_game_patch(info);
    render_gbarom_info(frame, info->romfn, is_superfw(&info->romh),
                       info->gcode, info->romh.version, p ? p->save_mode : -1);
    draw_central_text(msgs[lang_id][MSG_NOR_WRITE], frame, SCREEN_WIDTH / 2, GP_T + 84);
  } else {
    popup_selbar(frame, spop.selector);
    const char *ht = render_gbarom_patching(frame, &spop.p.norwr.i, spop.selector);
    if (ht) {
      unsigned twidth = font_width(ht);
      if (twidth > GP_TW)
        draw_text_ovf_rotate(ht, frame, GP_LX, GP_HELP, GP_TW, &spop.anim);
      else
        draw_central_text_ovf(ht, frame, SCREEN_WIDTH/2, GP_HELP, GP_TW);
    }
  }
}

SIZE_OPT void render_gba_norload(volatile uint8_t *frame) {
  box_clipped(frame, GP_L, GP_R, GP_T, GP_B, FG_COLOR, BG_COLOR);

  const t_flash_game_entry *e = spop.p.norld.e;
  static const uint16_t tabs[] = { MSG_GBALOAD_MINFO, MSG_GBALOAD_OPTS };
  popup_tabs(frame, spop.submenu, tabs, 2);
  if (spop.submenu == GbaLoadPopInfo) {
    int save_type = GET_GATTR_SAVEM(e->gattrs);
    char gcode[5] = {
      e->gamecode & 0xFF, (e->gamecode >> 8) & 0xFF, (e->gamecode >> 16) & 0xFF, e->gamecode >> 24, 0
    };
    render_gbarom_info(frame, e->game_name, false, gcode, e->gamever, save_type);
    draw_central_text(msgs[lang_id][MSG_NOR_LAUNCH], frame, SCREEN_WIDTH / 2, GP_T + 84);
  } else {
    bool rtc_patching = e->gattrs & GATTR_RTC;
    popup_selbar(frame, spop.selector);
    const char *ht = render_gbarom_loading(frame, &spop.p.norld.l, rtc_patching, spop.selector);
    if (ht) {
      unsigned twidth = font_width(ht);
      if (twidth > GP_TW)
        draw_text_ovf_rotate(ht, frame, GP_LX, GP_HELP, GP_TW, &spop.anim);
      else
        draw_central_text_ovf(ht, frame, SCREEN_WIDTH/2, GP_HELP, GP_TW);
    }
  }
}
#endif

// Question window: a small window on top of the page with the question and the two buttons
// (up/down switch them), as tall as the question needs.
#define QP_W        200
#define QP_L        ((SCREEN_WIDTH - QP_W) / 2)
static int qp_top, qp_bot;

void render_popupq(volatile uint8_t *frame, unsigned fcnt) {
  const unsigned maxw = QP_W - 16;
  const unsigned lines = MIN(6U, wrapped_lines(spop.qpop.message, maxw));
  const int h = 8 + lines * 16 + 4 + 20 + 4 + 20 + 8;
  qp_top = MAX(18, 88 - h / 2);
  qp_bot = qp_top + h;
  box_clipped(frame, QP_L, QP_L + QP_W, qp_top, qp_bot, FG_COLOR, BG_COLOR);
  draw_central_text_wrapped(spop.qpop.message, frame, SCREEN_WIDTH / 2, qp_top + 6, maxw);

  const int b0 = qp_top + 8 + lines * 16 + 4, b1 = b0 + 24;
  draw_button_box(frame, QP_L + 12, QP_L + QP_W - 12, b0, b0 + 20, spop.qpop.option == 0);
  draw_button_box(frame, QP_L + 12, QP_L + QP_W - 12, b1, b1 + 20, spop.qpop.option != 0);
  draw_central_text(spop.qpop.default_button, frame, SCREEN_WIDTH / 2, b0 + 2);
  draw_central_text(spop.qpop.confirm_button, frame, SCREEN_WIDTH / 2, b1 + 2);
}

void render_rtcpop(volatile uint8_t *frame) {
  box_clipped(frame, RT_L, RT_R, RT_T, RT_B, FG_COLOR, BG_COLOR);

  draw_central_text_ovf(msgs[lang_id][MSG_DEF_RTCVAL], frame, SCREEN_WIDTH/2, RT_T + 4, RT_R - RT_L - 12);

  const t_dec_date *v = &spop.rtcpop.val;
  char thour[3] = {'0' + v->hour /10, '0' + v->hour  % 10, 0};
  char tmins[3] = {'0' + v->min  /10, '0' + v->min   % 10, 0};
  char tdays[3] = {'0' + v->day  /10, '0' + v->day   % 10, 0};
  char tmont[3] = {'0' + v->month/10, '0' + v->month % 10, 0};
  char tyear[5] = {'2', '0', '0' + v->year/10, '0' + v->year % 10, 0};

  draw_central_text(tyear, frame,  60, RT_T + 40);
  draw_central_text("-",   frame,  80, RT_T + 40);
  draw_central_text(tmont, frame,  94, RT_T + 40);
  draw_central_text("-",   frame, 106, RT_T + 40);
  draw_central_text(tdays, frame, 120, RT_T + 40);
  draw_central_text(thour, frame, 154, RT_T + 40);
  draw_central_text(":",   frame, 166, RT_T + 40);
  draw_central_text(tmins, frame, 180, RT_T + 40);

  const uint8_t cox[] = {
    60, 94, 120, 154, 180
  };
  draw_central_text("⯅", frame, cox[spop.rtcpop.selector], RT_T + 24);
  draw_central_text("⯆", frame, cox[spop.rtcpop.selector], RT_T + 56);
}

// Settings of each group, in order (the save button is always the last row of every group).
static const uint8_t set_groups[SetGrpCNT][10] = {
  { SettUiTheme, SettUiLang,
    #ifdef BUNDLE_FONT10
    SettUiFont,
    #endif
    SettUiAnim, SettUiFx, SettUiSound, SettUiArt, SettUiASpd, SettUiHid, 0xFF },
  { SettHotkey, SettBootType, SettFastSD,
    #ifdef SUPPORT_NORGAMES
    SettVerifyNOR,
    #endif
    SettFastEWRAM, SettCheatEn, 0xFF },
  { SettSaveLoc,
    #ifdef SUPPORT_NORGAMES
    SettSaveLocNOR,
    #endif
    SettSaveBkp, SettStateLoc, DefsSavePol, DefsPrefDS, 0xFF },
  { DefsPatchEng, DefsGamMenu, DefsLoadPol, DefsRTCEnb, DefsRTCVal, DefsRTCSpeed, 0xFF },
};

static const uint16_t set_group_msgs[SetGrpCNT] = {
  MSG_SETG_UI, MSG_SETG_SYS, MSG_SETG_SAVE, MSG_SETG_GAME,
};

// Number of settings in a group (without the save button).
static unsigned set_group_len(unsigned g) {
  unsigned n = 0;
  while (set_groups[g][n] != 0xFF)
    n++;
  return n;
}

// Setting number for a row of a group (the row after the last setting is the save button).
static unsigned set_row_id(unsigned g, unsigned row) {
  return set_groups[g][row] == 0xFF ? (unsigned)SettSave : set_groups[g][row];
}

static void set_sync_selector() {
  smenu.set.selector = set_row_id(smenu.set.group, smenu.set.idx[smenu.set.group]);
}

// Fills the texts of a row of the settings window.
// Returns 0 for a regular row, 1 for a section title, 2 for the save button.
static int settings_row(unsigned idx, const char **label, const char **value, char *vb, unsigned vbsz) {
  *value = NULL;
  *label = "";
  switch (idx) {
  case SettTitle1:
    *label = msgs[lang_id][MSG_SET_TITL1];
    return 1;
  case SettTitle2:
    *label = msgs[lang_id][MSG_SET_TITL2];
    return 1;
  case SettSave:
    *label = msgs[lang_id][MSG_UIS_SAVE];
    return 2;
  case SettHotkey:
    *label = msgs[lang_id][MSG_SETT_HOTK];
    npf_snprintf(vb, vbsz, "< %s >", hotkey_list[hotkey_combo].cname);
    *value = vb;
    break;
  case SettBootType:
    *label = msgs[lang_id][MSG_SETT_BOOT];
    *value = msgs[lang_id][MSG_BOOT_TYPE0 + boot_bios_splash];
    break;
  case SettFastSD:
    *label = msgs[lang_id][MSG_SETT_FASTSD];
    *value = msgs[lang_id][use_slowld ? MSG_KNOB_DISABLED : MSG_KNOB_ENABLED];
    break;
  #ifdef SUPPORT_NORGAMES
  case SettVerifyNOR:
    *label = msgs[lang_id][MSG_SETT_VERNOR];
    *value = msgs[lang_id][use_verify_nor ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  #endif
  case SettFastEWRAM:
    *label = msgs[lang_id][MSG_SETT_FASTEW];
    *value = msgs[lang_id][use_fastew ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  case SettSaveLoc:
    *label = msgs[lang_id][MSG_SETT_SAVET];
    if (save_path_default == SaveRomName)
      *value = msgs[lang_id][MSG_NEXTTO_ROM];
    else {
      npf_snprintf(vb, vbsz, "< %s >", save_paths[save_path_default]);
      *value = vb;
    }
    break;
  #ifdef SUPPORT_NORGAMES
  case SettSaveLocNOR:
    *label = msgs[lang_id][MSG_SETT_SAVETX];
    npf_snprintf(vb, vbsz, "< %s >", save_paths[save_path_nor_default]);
    *value = vb;
    break;
  #endif
  case SettSaveBkp:
    *label = msgs[lang_id][MSG_SETT_SAVEBK];
    npf_snprintf(vb, vbsz, "< %u >", backup_sram_default);
    *value = vb;
    break;
  case SettStateLoc:
    *label = msgs[lang_id][MSG_SETT_STATET];
    npf_snprintf(vb, vbsz, "< %s >", savestates_paths_display[state_path_default]);
    *value = vb;
    break;
  case SettCheatEn:
    *label = msgs[lang_id][MSG_SETT_CHTEN];
    *value = msgs[lang_id][enable_cheats ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  case DefsPatchEng:
    *label = msgs[lang_id][MSG_DEFS_PATCH];
    *value = msgs[lang_id][MSG_PATCH_TYPE0 + patcher_default];
    break;
  case DefsGamMenu:
    *label = msgs[lang_id][MSG_LOADER_MENU];
    *value = msgs[lang_id][MSG_KNOB_DISABLED + ingamemenu_default];
    break;
  case DefsRTCEnb:
    *label = msgs[lang_id][MSG_LOADER_RTCE];
    *value = msgs[lang_id][MSG_KNOB_DISABLED + rtcpatch_default];
    break;
  case DefsRTCVal: {
    t_dec_date d;
    timestamp2date(rtcvalue_default, &d);
    *label = msgs[lang_id][MSG_DEF_RTCVAL];
    npf_snprintf(vb, vbsz, "%02d/%02d/%02d %02d:%02d", d.year, d.month, d.day, d.hour, d.min);
    *value = vb;
    break;
  }
  case DefsRTCSpeed: {
    unsigned spdmsg = rtcspeed_default ? (MSG_UIS_SPD0 + rtcspeed_default - 1) : MSG_STILLRTC;
    *label = msgs[lang_id][MSG_DEF_SPEED];
    npf_snprintf(vb, vbsz, "< %s >", msgs[lang_id][spdmsg]);
    *value = vb;
    break;
  }
  case DefsLoadPol:
    *label = msgs[lang_id][MSG_LOADER_LOADP];
    *value = msgs[lang_id][MSG_DEF_LOADP0 + (autoload_default ^ 1)];
    break;
  case DefsSavePol:
    *label = msgs[lang_id][MSG_LOADER_SAVEP];
    *value = msgs[lang_id][autosave_default ? MSG_DEF_SAVEP0 : MSG_DEF_SAVEP1];
    break;
  case DefsPrefDS:
    *label = msgs[lang_id][MSG_LOADER_PREFDS];
    *value = msgs[lang_id][autosave_prefer_ds ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  case SettUiTheme:
    *label = msgs[lang_id][MSG_UIS_THEME];
    npf_snprintf(vb, vbsz, "< %s >", msgs[lang_id][MSG_THEME_00 + menu_theme]);
    *value = vb;
    break;
  case SettUiLang:
    *label = msgs[lang_id][MSG_UIS_LANG];
    npf_snprintf(vb, vbsz, "< %s >", msgs[lang_id][MSG_LANG_NAME]);
    *value = vb;
    break;
  case SettUiASpd:
    *label = msgs[lang_id][MSG_UIS_ANSPD];
    npf_snprintf(vb, vbsz, "< %s >", msgs[lang_id][MSG_UIS_SPD0 + anim_speed]);
    *value = vb;
    break;
  #ifdef BUNDLE_FONT10
  case SettUiFont:
    *label = msgs[lang_id][MSG_UIS_FONT];
    npf_snprintf(vb, vbsz, "< %upx >", font_size ? 10U : 12U);
    *value = vb;
    break;
  #endif
  case SettUiAnim:
    *label = msgs[lang_id][MSG_UIS_ANIM];
    *value = msgs[lang_id][ui_anim ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  case SettUiFx:
    *label = msgs[lang_id][MSG_UIS_FX];
    *value = msgs[lang_id][ui_fx ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  case SettUiArt:
    *label = msgs[lang_id][MSG_UIS_ART];
    *value = msgs[lang_id][ui_art ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED];
    break;
  case SettUiSound:
    *label = msgs[lang_id][MSG_UIS_SOUND];
    npf_snprintf(vb, vbsz, "< %s >", msgs[lang_id][MSG_SND_0 + ui_sound]);
    *value = vb;
    break;
  case SettUiHid:
    *label = msgs[lang_id][MSG_UIS_BHID];
    *value = msgs[lang_id][hide_hidden ? MSG_KNOB_DISABLED : MSG_KNOB_ENABLED];
    break;
  }
  return 0;
}

// Help message for the currently selected setting.
static const char *settings_help(char *tmp, unsigned tmpsz) {
  const int sel = smenu.set.selector;
  if (sel == SettSaveLoc) {
    if (save_path_default == SaveRomName)
      return msgs[lang_id][MSG_SAVE_TYPE_NR];
    npf_snprintf(tmp, tmpsz, msgs[lang_id][MSG_SAVE_TYPE_PT], save_paths[save_path_default]);
    return tmp;
  }
  if (sel == SettStateLoc) {
    npf_snprintf(tmp, tmpsz, msgs[lang_id][MSG_STATE_TYPE_PT], savestates_paths[state_path_default]);
    return tmp;
  }
  #ifdef SUPPORT_NORGAMES
  if (sel == SettSaveLocNOR) {
    npf_snprintf(tmp, tmpsz, msgs[lang_id][MSG_SAVE_TYPE_PTX], save_paths[save_path_nor_default]);
    return tmp;
  }
  #endif
  unsigned help_msg = sel == SettBootType ? MSG_BOOT_TYPE_I0 + boot_bios_splash :
                      sel == SettSaveBkp  ? MSG_BACKUP_I :
                      sel == SettFastSD   ? MSG_FASTSD_I :
                      sel == SettFastEWRAM? MSG_FASTEW_I :
                      sel == DefsPatchEng ? MSG_PATCH_TYPE_I0 + patcher_default :
                      sel == DefsLoadPol  ? MSG_DEF_LOADP_I0 + (autoload_default ^ 1) :
                      sel == DefsSavePol  ? MSG_DEF_SAVEP_I0 + (autosave_default ^ 1) :
                      sel == DefsPrefDS   ? MSG_LOADER_PREFDSI :
                      #ifdef BUNDLE_FONT10
                      sel == SettUiFont   ? MSG_UIS_FONTI :
                      #endif
                      #ifdef SUPPORT_NORGAMES
                      sel == SettVerifyNOR ? MSG_VERNOR_I :
                      #endif
                      MSG_EMPTY;
  return msgs[lang_id][help_msg];
}

// Tabs of the START window: the four settings groups, then tools and info.
enum {
  SysTabTools = SetGrpCNT,
  SysTabInfo,
  SysTabCNT
};

static const uint16_t sys_tab_msgs[SysTabCNT] = {
  MSG_SETG_UI, MSG_SETG_SYS, MSG_SETG_SAVE, MSG_SETG_GAME, MSG_SYS_TOOLS, MSG_SYS_INFO,
};

#define SYS_WIN_H   (CW_BOTTOM - SW_TOP + 2)    // Height of the window, it slides up from the bottom of the screen

static int sys_dy;                                              // Vertical offset while the window slides
static t_anim win_slide = { SYS_WIN_H * 16, SYS_WIN_H * 16 };   // Closed at the start
static t_anim tab_hl_x, tab_hl_w;                               // The current tab
static t_anim row_hl_y;                                         // Highlight bar of the selected row (list space)
static t_anim row_scr;                                          // Scroll of the rows (list space)
static uint8_t sys_hl_tab = 0xFF;                               // Tab the row animations belong to
static uint8_t sys_last_tab = 0xFF;

// The text of a row, drawn on top of the (moving) highlight bar.
static void sys_row_text(volatile uint8_t *frame, int y, const char *label, const char *value, unsigned reserve) {
  const unsigned tx = SYS_LEFT + 6;
  const unsigned xr = SYS_LEFT + 2 + CW_ROWW - 4;
  const unsigned vw = value ? MIN(font_width(value), 84U) : 0;
  const unsigned lw = xr - tx - (vw ? vw + 4 : 0) - reserve;
  draw_text_ovf(label, frame, tx, y + sys_dy - 2, lw);
  if (value)
    draw_rightj_ovf(value, frame, xr, y + sys_dy - 2, vw);
}

// A slider with max notches (value 0..max-1) whose right edge is at xr.
static void sys_slider(volatile uint8_t *frame, int xr, int y, unsigned val, unsigned max) {
  const int sp = 12, w = (int)(max - 1) * sp + 6, x = xr - w, yy = y + sys_dy;
  fill_rect(frame, x, yy + 5, w, 2, FT_COLOR);
  for (unsigned i = 0; i < max; i++)
    fill_rect(frame, x + (int)i * sp + 2, yy + 3, 2, 6, FT_COLOR);
  fill_rect(frame, x + (int)val * sp, yy + 1, 6, 10, FT_COLOR);
}

// Animates the highlight bar and the scroll of the rows (when there are more than fit).
// Returns the first visible row and the pixels it is scrolled up by.
static void sys_rows_anim(unsigned tab, unsigned sel, unsigned total, int *first, int *frac) {
  const int rh16 = CW_ROWH * 16;
  int base = (int)sel - 3;                              // Keeps the selection around the middle
  if (base > (int)total - CW_ROWS)
    base = (int)total - CW_ROWS;
  if (base < 0)
    base = 0;

  if (sys_hl_tab != tab) {
    anim_snap(&row_hl_y, (int)sel * rh16);
    anim_snap(&row_scr, base * rh16);
    sys_hl_tab = tab;
  } else {
    anim_to(&row_hl_y, (int)sel * rh16);
    anim_to(&row_scr, base * rh16);
    anim_step(&row_hl_y);
    anim_step(&row_scr);
  }
  *first = row_scr.cur / rh16;
  *frac = (row_scr.cur % rh16) / 16;
}

// Clips the drawing to the rows area (and the screen) / back to the whole screen.
static void sys_rows_clip(bool on) {
  if (on) {
    const int top = SW_ROW0Y + sys_dy;
    clip_y0 = top < 0 ? 0 : top;
    clip_y1 = top + CW_ROWS * CW_ROWH > SCREEN_HEIGHT ? SCREEN_HEIGHT : top + CW_ROWS * CW_ROWH;
  } else {
    clip_y0 = 0;
    clip_y1 = SCREEN_HEIGHT;
  }
}

static void sys_highlight_draw(volatile uint8_t *frame) {
  round_fill(frame, SYS_LEFT + 2, SW_ROW0Y + sys_dy + (row_hl_y.cur - row_scr.cur) / 16, CW_ROWW, CW_ROWH - 2, HI_COLOR, false);
}

// A thin scroll bar next to the rows, when they do not all fit.
static void sys_rows_scrollbar(volatile uint8_t *frame, unsigned total) {
  if (total <= CW_ROWS)
    return;
  const int track = CW_ROWS * CW_ROWH - 2;
  int th = track * CW_ROWS / (int)total;
  if (th < 8)
    th = 8;
  const int maxscr16 = ((int)total - CW_ROWS) * CW_ROWH * 16;
  int pos = maxscr16 > 0 ? (track - th) * row_scr.cur / maxscr16 : 0;
  if (pos < 0)
    pos = 0;
  if (pos > track - th)
    pos = track - th;
  fill_rect(frame, SYS_LEFT + 2 + CW_ROWW, SW_ROW0Y + sys_dy, 2, track, FG_COLOR);
  fill_rect(frame, SYS_LEFT + 2 + CW_ROWW, SW_ROW0Y + sys_dy + pos, 2, th, HI_COLOR);
}

// Rows of a settings group (the UI group has more rows than fit, the rows scroll).
static void render_sys_settings(volatile uint8_t *frame, unsigned grp) {
  const unsigned total = set_group_len(grp) + 1;
  const char *labels[10], *values[10];
  char vbs[10][48];
  int kinds[10];
  int first, frac;

  for (unsigned i = 0; i < total; i++)
    kinds[i] = settings_row(set_row_id(grp, i), &labels[i], &values[i], vbs[i], sizeof(vbs[i]));
  sys_rows_anim(grp, smenu.set.idx[grp], total, &first, &frac);

  // Backgrounds first (the save button is a bar), then the highlight, then the texts
  sys_rows_clip(true);
  for (int k = 0; k <= CW_ROWS && first + k < (int)total; k++) {
    const int ry = SW_ROW0Y + sys_dy + k * CW_ROWH - frac;
    if (kinds[first + k] == 0)
      fill_rect(frame, SYS_LEFT + 2, ry, CW_ROWW, CW_ROWH - 2, BG_COLOR);
    else
      round_fill(frame, SYS_LEFT + 2, ry, CW_ROWW, CW_ROWH - 2, FG_COLOR, false);
  }
  sys_highlight_draw(frame);

  for (int k = 0; k <= CW_ROWS && first + k < (int)total; k++) {
    const unsigned i = first + k;
    const int y = SW_ROW0Y + k * CW_ROWH - frac;
    const unsigned id = set_row_id(grp, i);
    if (kinds[i] != 0) {
      draw_central_text(labels[i], frame, SYS_CX, y + sys_dy - 2);     // Save button
    }
    else if (id == SettUiASpd) {
      sys_row_text(frame, y, labels[i], NULL, 64);
      sys_slider(frame, SYS_LEFT + 2 + CW_ROWW - 6, y, anim_speed, animspd_cnt);
    }
    else if (values[i] == msgs[lang_id][MSG_KNOB_ENABLED] || values[i] == msgs[lang_id][MSG_KNOB_DISABLED]) {
      // On/off: a check box and the word (a switch drawing was hard to read)
      const bool on = values[i] == msgs[lang_id][MSG_KNOB_ENABLED];
      sys_row_text(frame, y, labels[i], msgs[lang_id][on ? MSG_SW_ON : MSG_SW_OFF], 0);
    }
    else
      sys_row_text(frame, y, labels[i], values[i], 0);
  }
  sys_rows_clip(false);
  sys_rows_scrollbar(frame, total);

  // Help bar at the bottom of the window (key hints if there is no help text)
  char tmp[128];
  const char *help = settings_help(tmp, sizeof(tmp));
  if (!help[0])
    help = msgs[lang_id][MSG_SETG_HINT];
  round_fill(frame, SYS_LEFT + 2, SW_HELPY + sys_dy, CW_RIGHT - SYS_LEFT - 4, 16, FG_COLOR, false);
  draw_text_ovf_rotate(help, frame, SYS_LEFT + 6, SW_HELPY + sys_dy,
                       CW_RIGHT - SYS_LEFT - 12, &smenu.anim_state);
}

// Info tab: a few lines about the firmware/flash/patch database/SD card (left/right switch them)
// and, below them, the firmware flashing unlock button with the risks.
SIZE_OPT static void render_sys_info(volatile uint8_t *frame) {
  uint32_t vmaj = VERSION_WORD >> 16;
  uint32_t vmin = VERSION_WORD & 0xFFFF;
  uint32_t gitver = VERSION_SLUG_WORD;
  char l0[64], l1[64], l2[64], tmp2[32];
  const unsigned x = SYS_LEFT + 8;
  const unsigned maxw = CW_RIGHT - SYS_LEFT - 16;

  switch (smenu.info.selector) {
  case 0:
    npf_snprintf(l0, sizeof(l0), "SuperFW by davidgf");
    npf_snprintf(l1, sizeof(l1), "Version %lu.%lu " CUSTOM_NAME " v%u", vmaj, vmin, (unsigned)CUSTOM_VERSION);
    npf_snprintf(l2, sizeof(l2), FW_FLAVOUR " variant (%08lx)", gitver);
    break;
  case 1:
    npf_snprintf(l0, sizeof(l0), "Flash info");
    npf_snprintf(l1, sizeof(l1), "Dev ID: %08lx", flashinfo.deviceid);
    if (flashinfo.size && flashinfo.blksize && flashinfo.blkcount) {
      human_size_kb(tmp2, sizeof(tmp2), flashinfo.size >> 10);
      npf_snprintf(l2, sizeof(l2), "%s [%lu * %lu]", tmp2, flashinfo.blksize, flashinfo.blkcount);
      if (flashinfo.regioncnt != 1)
        strcat(l2, " !");
    } else {
      npf_snprintf(l2, sizeof(l2), "No CFI (fixed %dKiB)", FW_MAX_SIZE_KB);
    }
    break;
  case 2:
    npf_snprintf(l0, sizeof(l0), "%s", msgs[lang_id][MSG_DBPINFO]);
    npf_snprintf(l1, sizeof(l1), "%s - %s", pdbinfo.version, pdbinfo.date);
    npf_snprintf(l2, sizeof(l2), "Game count: %lu", pdbinfo.patch_count);
    break;
  default:
    npf_snprintf(l0, sizeof(l0), "SD Card ID: %02x | %04x", sd_info.manufacturer, sd_info.oemid);
    human_size_kb(tmp2, sizeof(tmp2), sd_info.block_cnt / 2);
    npf_snprintf(l1, sizeof(l1), "Type: %s  Size: %s", sd_info.sdhc ? "SDHC" : "SDSC", tmp2);
    npf_snprintf(l2, sizeof(l2), "Info: %c%c%c%c%c (%d/%d)",
      sd_info.prodname[0] ?: '#', sd_info.prodname[1] ?: '#',
      sd_info.prodname[2] ?: '#', sd_info.prodname[3] ?: '#',
      sd_info.prodname[4] ?: '#', 2000 + sd_info.year, sd_info.month);
    break;
  }

  // Page indicator on the first line
  const int ty = SW_ROW0Y - 2 + sys_dy;
  char ind[16];
  npf_snprintf(ind, sizeof(ind), "< %u/4 >", smenu.info.selector + 1U);
  draw_text_ovf(l0, frame, x, ty, maxw - font_width(ind) - 8);
  draw_rightj_text(ind, frame, CW_RIGHT - 8, ty);
  draw_text_ovf(l1, frame, x, ty + 14, maxw);
  draw_text_ovf(l2, frame, x, ty + 28, maxw);

  // Firmware flashing: a button that temporarily allows it (until the next boot), and the risks
  // (scrolling in the help bar at the bottom, the window is small)
  const int by = SW_ROW0Y + 46 + sys_dy;
  box_clipped(frame, SYS_LEFT + 8, CW_RIGHT - 8, by, by + 20, FG_COLOR, enable_flashing ? (int)BG_COLOR : (int)HI_COLOR);
  draw_central_text_ovf(msgs[lang_id][enable_flashing ? MSG_FLASH_REVOKE : MSG_FLASH_ALLOW],
                        frame, SYS_CX, by + 2, CW_RIGHT - SYS_LEFT - 24);
  round_fill(frame, SYS_LEFT + 2, SW_HELPY + sys_dy, CW_RIGHT - SYS_LEFT - 4, 16, FG_COLOR, false);
  draw_text_ovf_rotate(msgs[lang_id][MSG_FLASH_RISK], frame, SYS_LEFT + 6, SW_HELPY + sys_dy,
                       CW_RIGHT - SYS_LEFT - 12, &smenu.anim_state);
}

SIZE_OPT static void render_sys_tools(volatile uint8_t *frame) {
  int first, frac;
  sys_rows_anim(SysTabTools, smenu.tools.selector, ToolsMAX, &first, &frac);

  sys_rows_clip(true);
  for (int k = 0; k <= CW_ROWS && first + k < ToolsMAX; k++)
    fill_rect(frame, SYS_LEFT + 2, SW_ROW0Y + sys_dy + k * CW_ROWH - frac, CW_ROWW, CW_ROWH - 2, BG_COLOR);
  sys_highlight_draw(frame);
  for (int k = 0; k <= CW_ROWS && first + k < ToolsMAX; k++)
    sys_row_text(frame, SW_ROW0Y + k * CW_ROWH - frac, msgs[lang_id][MSG_TOOLS0_SDRAM + first + k], NULL, 0);
  sys_rows_clip(false);
  sys_rows_scrollbar(frame, ToolsMAX);

  round_fill(frame, SYS_LEFT + 2, SW_HELPY + sys_dy, CW_RIGHT - SYS_LEFT - 4, 16, FG_COLOR, false);
  draw_text_ovf(msgs[lang_id][MSG_HINT_TOOLS], frame, SYS_LEFT + 6, SW_HELPY + sys_dy, CW_RIGHT - SYS_LEFT - 12);
}

// The START window: tabs on top (L/R switch them), the content of the tab below. The current tab
// has the color of the page below (it opens into it, like the tabs of a folder). The window slides
// up when it opens and down when it closes, and the highlights glide.
void render_system(volatile uint8_t *frame) {
  anim_to(&win_slide, spop.pop_num == POPUP_SYSTEM ? 0 : SYS_WIN_H * 16);
  anim_step(&win_slide);
  sys_dy = win_slide.cur / 16;
  if (sys_dy >= SYS_WIN_H) {
    sys_dy = 0;
    sys_hl_tab = 0xFF;       // The next opening starts with the highlights in place
    sys_last_tab = 0xFF;
    return;
  }
  if (tilemode && ovl_slide_ok) {
    ovl_dy = sys_dy;         // The overlay layer scrolls, the window is drawn where it ends
    sys_dy = 0;
  }

  box_clipped(frame, SYS_LEFT, CW_RIGHT, SW_TOP + sys_dy, CW_BOTTOM + sys_dy, FG_COLOR, BG_COLOR);

  // Tab strip, the tabs get narrower if the texts do not fit
  const unsigned cur = smenu.sys_tab;
  unsigned w[SysTabCNT], px[SysTabCNT], sum = 0;
  for (unsigned i = 0; i < SysTabCNT; i++) {
    w[i] = (font_width(msgs[lang_id][sys_tab_msgs[i]]) + 6 + 1) & ~1U;
    sum += w[i];
  }
  const unsigned avail = CW_RIGHT - SYS_LEFT - 8 - 2 * (SysTabCNT - 1);
  if (sum > avail)
    for (unsigned i = 0; i < SysTabCNT; i++)
      w[i] = MAX(12U, (w[i] * avail / sum) & ~1U);

  unsigned x = SYS_LEFT + 4;
  for (unsigned i = 0; i < SysTabCNT; i++) {
    px[i] = x;
    x += w[i] + 2;
  }
  if (sys_last_tab == 0xFF) {
    anim_snap(&tab_hl_x, px[cur] * 16);
    anim_snap(&tab_hl_w, w[cur] * 16);
  } else {
    anim_to(&tab_hl_x, px[cur] * 16);
    anim_to(&tab_hl_w, w[cur] * 16);
    anim_step(&tab_hl_x);
    anim_step(&tab_hl_w);
  }
  sys_last_tab = cur;

  fill_rect(frame, SYS_LEFT + 2, SW_TAB_Y + sys_dy, CW_RIGHT - SYS_LEFT - 4, SW_TAB_H, FG_COLOR);
  round_fill(frame, (tab_hl_x.cur / 16) & ~1U, SW_TAB_Y + 2 + sys_dy, (tab_hl_w.cur / 16) & ~1U,
             SW_ROW0Y - SW_TAB_Y - 2, BG_COLOR, true);
  for (unsigned i = 0; i < SysTabCNT; i++)
    draw_text_ovf(msgs[lang_id][sys_tab_msgs[i]], frame, px[i] + 3, SW_TAB_Y + sys_dy, w[i] - 3);

  // The content of the tab slides when the tab (or the info panel) changes
  pane_begin(pane_slide(&sys_pane, cur << 4 | (cur == SysTabInfo ? smenu.info.selector : 0)),
             SYS_LEFT + 2, CW_RIGHT - 2);
  if (cur < SetGrpCNT)
    render_sys_settings(frame, cur);
  else if (cur == SysTabTools)
    render_sys_tools(frame);
  else
    render_sys_info(frame);
  pane_end();
  sys_dy = 0;
}

// Tabs that L/R cycle through. Settings, tools and info live in the START menu.
static const uint8_t game_tabs[] = {
  MENUTAB_RECENT,
  MENUTAB_ROMBROWSE,
  #ifdef SUPPORT_NORGAMES
  MENUTAB_NORBROWSE,
  #endif
};
#define game_tab_cnt (sizeof(game_tabs) / sizeof(game_tabs[0]))

static const uint16_t game_tab_names[] = {
  MSG_TAB_RECENT,
  MSG_TAB_BROWSE,
  #ifdef SUPPORT_NORGAMES
  MSG_TAB_NOR,
  #endif
};

// Text tabs on the top bar, the current one is highlighted.
static void render_tabbar(volatile uint8_t *frame) {
  unsigned x = 4;
  for (unsigned i = 0; i < game_tab_cnt; i++) {
    const char *t = msgs[lang_id][game_tab_names[i]];
    const unsigned tw = (font_width(t) + 8 + 1) & ~1U;
    if (game_tabs[i] == smenu.menu_tab)
      round_fill(frame, x, 2, tw, 14, BG_COLOR, true);     // Same color as the list below: it opens into it
    draw_text_ovf(t, frame, x + 4, 0, tw - 4);
    x += tw + 2;
  }
  tabbar_end = x;
}

// ---- Effects: dim, fades, toast, button feedback ---------------------------------------------
static bool menu_ready = false;         // The video is set up, the menu can be drawn at any time
static uint8_t dim_level;               // 0..3: how much the page behind the windows is darkened
static uint8_t press_flash;             // Frames left of the selection bar flash after pressing A
static uint16_t fade_buf[512] __attribute__((section(".ewram")));        // Palette copy used by the fades
static uint8_t fade_level;              // 16: black ... 0: normal (fade in when the menu starts)
static const char *toast_msg;           // Message shown at the bottom, without blocking
static int toast_timer;                 // Frames left
#define TOAST_FRAMES    130

static void show_toast(const char *msg) {
  toast_msg = msg;
  toast_timer = TOAST_FRAMES;
}

static void fade_capture(void) {
  for (unsigned i = 0; i < 512; i++)
    fade_buf[i] = MEM_PALETTE[i];
}

// Palette brightness: level 0 is the captured palette, 16 is black.
static void fade_apply(unsigned level) {
  const unsigned k = 16 - level;
  for (unsigned i = 0; i < 512; i++) {
    const unsigned c = fade_buf[i];
    const unsigned r = ((c & 31) * k) >> 4;
    const unsigned g = (((c >> 5) & 31) * k) >> 4;
    const unsigned b = (((c >> 10) & 31) * k) >> 4;
    MEM_PALETTE[i] = r | (g << 5) | (b << 10);
  }
}

// Copies the menu colors to the palette bank of the tiles and to the sprite palette entries.
// Mixes two BGR555 colors: t/16 of b.
static uint16_t mix555(unsigned a, unsigned b, unsigned t) {
  unsigned r = 0;
  for (unsigned sh = 0; sh < 15; sh += 5) {
    const unsigned ca = (a >> sh) & 31, cb = (b >> sh) & 31;
    r |= ((ca * (16 - t) + cb * t + 8) / 16) << sh;
  }
  return r;
}

// Tile mode palette: bank TL_PALBANK holds the theme colors (nibbles 1..5), the page background
// gradient (TL_NIB_BGGRAD, 6 shades) and the bars gloss (TL_NIB_GLOSS, 4 shades). The selection bar
// sprite has its own shades.
static void tl_pal_sync(void) {
  volatile uint16_t *b = &MEM_PALETTE[TL_PALBANK * 16];
  const unsigned fg = MEM_PALETTE[FG_COLOR], bg = MEM_PALETTE[BG_COLOR];
  const unsigned sel = MEM_PALETTE[SEL_COLOR];
  b[1] = fg;
  b[2] = bg;
  b[3] = MEM_PALETTE[FT_COLOR];
  b[4] = MEM_PALETTE[HI_COLOR];
  b[5] = sel;
  for (unsigned i = 0; i < 5; i++)                  // Background: towards the bars color
    b[TL_NIB_BGGRAD + i] = mix555(bg, fg, i * 5 / 4);
  b[TL_NIB_EDGE] = mix555(fg, 0, 3);
  // Bars: lit from the top (softer on the dark themes, the text there is light too)
  const bool dark = (bg & 31) + ((bg >> 5) & 31) + ((bg >> 10) & 31) < 45;
  for (unsigned i = 0; i < 4; i++)
    b[TL_NIB_GLOSS + i] = mix555(fg, 0x7FFF, (3 - i) * (dark ? 1 : 3));
  MEM_PALETTE[256 + OPAL_BAR_HL] = mix555(sel, 0x7FFF, 8);
  MEM_PALETTE[256 + OPAL_BAR_1] = mix555(sel, 0x7FFF, 4);
  MEM_PALETTE[256 + OPAL_BAR_2] = mix555(sel, 0x7FFF, 2);
  MEM_PALETTE[256 + OPAL_BAR] = sel;
  MEM_PALETTE[256 + OPAL_BAR_3] = mix555(sel, 0, 2);
  MEM_PALETTE[256 + OPAL_BAR_4] = mix555(sel, 0, 4);
  MEM_PALETTE[256 + OPAL_THUMB] = mix555(sel, 0, 1);
}

static void render_toast(volatile uint8_t *frame) {
  if (!toast_msg)
    return;
  if (toast_timer <= 0) {
    toast_msg = NULL;
    return;
  }
  toast_timer -= (int)anim_frames;
  render_busy = true;

  int off = 0;      // Pixels below the final position (slides in and out)
  if (ui_anim) {
    if (toast_timer > TOAST_FRAMES - 8)
      off = (toast_timer - (TOAST_FRAMES - 8)) * 3;
    else if (toast_timer < 8)
      off = (8 - toast_timer) * 3;
  }
  const int y = 138 + off;
  box_clipped(frame, 20, 220, y, y + 18, FG_COLOR, HI_COLOR);
  draw_central_text_ovf(toast_msg, frame, SCREEN_WIDTH / 2, y, 192);
}

static bool popup_is_window(void);

// Updates the hardware effects once per frame: dim behind windows, selection bar flash, fade in.
static void update_effects(void) {
  // Dim the page behind the START window and the alert pop-ups (brightness effect, only applies
  // outside of the windows, see REG_WINOUT).
  const bool window = (spop.rtcpop.callback || spop.qpop.message || popup_is_window() ||
                       (win_slide.cur < (SYS_WIN_H - 30) * 16 && !(spop.pop_num && spop.pop_num != POPUP_SYSTEM)));
  const unsigned target = (ui_fx && (spop.alert_msg || window)) ? 3 : 0;
  if (!ui_anim)
    dim_level = target;
  else {
    for (unsigned f = 0; f < anim_frames && dim_level != target; f++)
      dim_level += dim_level < target ? 1 : -1;
  }
  if (dim_level != target)
    render_busy = true;

  if (tilemode) {
    // Fade in: everything darkened by the brightness effect. Dim: everything but the window (it is
    // in window 0, where the effects are off). Otherwise the alpha mode for the see-through sprites.
    static const uint8_t dim_bldy[4] = { 0, 3, 5, 7 };
    if (fade_level) {
      render_busy = true;
      fade_level = fade_level > anim_frames ? fade_level - anim_frames : 0;
      tl_regs.bldcnt = 0x00FF;
      tl_regs.bldy = fade_level;
    } else if (dim_level) {
      tl_regs.bldcnt = 0x00FF;
      tl_regs.bldy = dim_bldy[dim_level];
    } else if (list_dx) {
      // The list fades in as it slides: BG2 blended over the page (BG1, backdrop).
      const int d = list_dx < 0 ? -list_dx : list_dx;
      const unsigned eva = 16 - MIN(d * 16 / LT_DIST, 12);
      tl_regs.bldcnt = 0x0040 | 0x0004 | 0x0200 | 0x2000;
      tl_regs.bldalpha = eva | ((16 - eva) << 8);
      tl_regs.bldy = 0;
    } else {
      tl_regs.bldcnt = 0x1F40;
      tl_regs.bldy = 0;
    }
    if (fade_level || dim_level || !list_dx)
      tl_regs.bldalpha = 0x0808;
    MEM_PALETTE[256 + SEL_COLOR] = press_flash ? themes[menu_theme].hi_color : themes[menu_theme].hi_blend;
    MEM_PALETTE[SEL_COLOR] = press_flash ? themes[menu_theme].fg_color : themes[menu_theme].hi_color;
    tl_pal_sync();
    if (press_flash)
      press_flash = press_flash > anim_frames ? press_flash - anim_frames : 0;
    if (press_flash)
      render_busy = true;
    return;
  }

  if (dim_level) {
    // BG2 (first target) blended with the black backdrop (second target) at EVA/16, only where the
    // window effects are enabled (outside of the windows). The semi-transparent selection bar
    // sprites use the same coefficients: they get a bit more opaque, which is fine.
    static const uint16_t dim_alpha[4] = { 0x0808, 0x060D, 0x070B, 0x0709 };    // EVA | EVB << 8
    REG_BLDCNT = 0x3F44;
    REG_BLDALPHA = dim_alpha[dim_level];
    REG_WINOUT = 0x0034;
  } else if (img_dark || img_dark_on) {
    REG_BLDCNT = 0x00C4;     // (image viewer: BG2 darkened, menu_flip sets how much)
    REG_WINOUT = 0x0034;
  } else {
    REG_BLDCNT = 0x1F40;
    REG_BLDALPHA = 0x0808;
    REG_WINOUT = 0x0014;
  }

  // Fade in when the menu starts
  if (fade_level) {
    render_busy = true;      // One more frame after the last step, it sets the selection color
    fade_level = fade_level > anim_frames ? fade_level - anim_frames : 0;
    fade_apply(fade_level);
  }
  else {
    // Selection bar flash when pressing A
    MEM_PALETTE[256 + SEL_COLOR] = press_flash ? themes[menu_theme].hi_color : themes[menu_theme].hi_blend;
    MEM_PALETTE[SEL_COLOR] = press_flash ? themes[menu_theme].fg_color : themes[menu_theme].hi_color;
  }
  if (press_flash)
    press_flash = press_flash > anim_frames ? press_flash - anim_frames : 0;
  if (press_flash)
    render_busy = true;
}

// True when the last rendered frame is final: nothing is animating, so the screen only has to be
// redrawn again after a key press (or any other change of the menu state).
bool menu_is_idle(void) {
  return !render_busy;
}

// ---- Cover art: lookup and loading ------------------------------------------------------------
static bool art_code_valid(const char *c) {
  for (unsigned i = 0; i < 4; i++)
    if (!((c[i] >= 'A' && c[i] <= 'Z') || (c[i] >= '0' && c[i] <= '9')))
      return false;
  return true;
}

// Reads the game code, version and size of a ROM file (from its header).
static bool art_read_header(const char *path, char *code, uint8_t *ver, uint32_t *size) {
  const char *ext = find_extension(path);
  if (!ext || (strcasecmp(ext, "gba") && strcasecmp(ext, "agb")))
    return false;

  FIL fd;
  if (FR_OK != f_open(&fd, path, FA_READ))
    return false;
  uint32_t hdr[0xC0 / 4];
  UINT rd = 0;
  const bool ok = FR_OK == f_read(&fd, hdr, sizeof(hdr), &rd) && rd == sizeof(hdr);
  *size = f_size(&fd);
  f_close(&fd);
  if (!ok)
    return false;

  memcpy(code, &((const uint8_t*)hdr)[0xAC], 4);
  *ver = ((const uint8_t*)hdr)[0xBC];
  return art_code_valid(code);
}

// Loads a picture (.img file) into art_pix and the palette. False if it can't be used.
static bool art_load_path(const char *path) {
  FIL fd;
  if (FR_OK != f_open(&fd, path, FA_READ))
    return false;

  uint32_t hdr[3];
  uint32_t palbuf[ART_MAX_COLORS / 2];
  UINT rd = 0;
  bool ok = FR_OK == f_read(&fd, hdr, sizeof(hdr), &rd) && rd == sizeof(hdr) && hdr[0] == 0x41574653;   // "SFWA"
  const unsigned w = hdr[1] & 0xFFFF, h = hdr[1] >> 16, n = hdr[2] & 0xFFFF;
  const bool transp = (hdr[2] >> 16) & 1;     // Palette index 0 is see-through
  ok = ok && w >= 2 && w <= ART_MAX_W && !(w & 1) && h >= 1 && h <= ART_MAX_H && n >= 1 && n <= ART_MAX_COLORS;
  ok = ok && FR_OK == f_read(&fd, palbuf, n * 2, &rd) && rd == n * 2;
  ok = ok && FR_OK == f_read(&fd, art_pix, w * h, &rd) && rd == w * h;
  f_close(&fd);
  if (!ok)
    return false;

  for (unsigned i = 0; i < w * h; i++)
    art_pix[i] = (transp && !art_pix[i]) ? BG_COLOR : art_pix[i] + ART_PAL_BASE;
  // The copy for the fade gets it too: the boot fade-in rewrites the palette from that copy
  // every frame (the first cover is usually looked up while it still runs).
  for (unsigned i = 0; i < n; i++)
    MEM_PALETTE[ART_PAL_BASE + i] = fade_buf[ART_PAL_BASE + i] = ((const uint16_t*)palbuf)[i];
  if (fade_level && !tilemode)
    fade_apply(fade_level);
  art.w = w;
  art.h = h;
  art_pixgen++;
  return true;
}

// The cover of a game code.
static bool art_load_file(const char *code) {
  char path[48];
  npf_snprintf(path, sizeof(path), SUPERFW_DIR "/art/%c/%c/%c%c%c%c.img",
               code[0], code[1], code[0], code[1], code[2], code[3]);
  return art_load_path(path);
}

// What to show when there is no cover: a picture of the console of the file type (see
// tools/system-art.py), icons for saves, firmware, other files and folders. Always sets a text
// label, which gets drawn if the picture is missing too (so the panel is never empty).
static void art_load_fallback(const char *fname, bool isdir) {
  static const struct { const char *ext; const char *sys; } types[] = {
    {"gba", "gba"}, {"agb", "gba"}, {"gb", "gb"}, {"gbc", "gbc"}, {"nes", "nes"}, {"sms", "sms"},
    {"gg", "gg"}, {"sg", "sg"}, {"sv", "sv"}, {"ngp", "ngp"}, {"ngc", "ngc"}, {"pce", "pce"},
    {"ws", "ws"}, {"wsc", "wsc"}, {"pc2", "ws"}, {"sav", "sav"}, {"fw", "fw"},
    {"bmp", "img"}, {"jpg", "img"}, {"jpeg", "img"},
  };
  const char *ext = isdir ? NULL : find_extension(fname);
  const char *sys = isdir ? "dir" : "file";
  if (ext)
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++)
      if (!strcasecmp(types[i].ext, ext))
        sys = types[i].sys;

  // Label: the extension in capitals (or FILE / DIR)
  const char *lbl = isdir ? "DIR" : (ext && strlen(ext) <= 5) ? ext : "FILE";
  unsigned i = 0;
  for (; lbl[i] && i < sizeof(art.label) - 1; i++)
    art.label[i] = (lbl[i] >= 'a' && lbl[i] <= 'z') ? lbl[i] - 32 : lbl[i];
  art.label[i] = 0;

  char path[48];
  npf_snprintf(path, sizeof(path), SUPERFW_DIR "/art/sys/%s.img", sys);
  art.loaded = art_load_path(path);
}

// Looks up the save type of a game in the patch database.
static int art_save_type(const char *code, uint8_t ver) {
  const uint8_t gc[5] = { (uint8_t)code[0], (uint8_t)code[1], (uint8_t)code[2], (uint8_t)code[3], ver };
  t_patch pt;
  set_supercard_mode(MAPPED_SDRAM, true, false);
  const bool found = patchmem_lookup(gc, (uint8_t*)ROM_PATCHDB_U8, &pt);
  set_supercard_mode(MAPPED_SDRAM, true, true);
  return found ? pt.save_mode : -1;
}

// Looks up the information and picture of the selected entry of the current list.
static void art_lookup(void) {
  art.loaded = art.isfile = art.hascode = false;
  art.save = -1;
  art.size = 0;
  art.play = 0;
  art.label[0] = 0;

  switch (smenu.menu_tab) {
  case MENUTAB_RECENT: {
    const int sel = smenu.recent.selector;
    if (sel < 0 || sel >= (int)smenu.recent.maxentries)
      return;
    const t_rentry *e = &sdr_state->rentries[sel];
    art.isfile = true;
    if (!(e->flags & FLAG_RECENT_NOR))
      art.play = playtime_get(playtime_key(e->fpath));
    #ifdef SUPPORT_NORGAMES
    if (e->flags & FLAG_RECENT_NOR) {      // (a game in the NOR flash, no file to read)
      art_load_fallback("x.gba", false);
      return;
    }
    #endif
    uint8_t ver;
    if (art_read_header(e->fpath, art.code, &ver, &art.size)) {
      art.code[4] = 0;
      art.hascode = true;
      art.save = art_save_type(art.code, ver);
      art.loaded = art_load_file(art.code);
    }
    if (!art.loaded)
      art_load_fallback(e->fpath, false);
    return;
  }
  case MENUTAB_ROMBROWSE: {
    const int sel = smenu.browser.selector;
    if (sel < 0 || sel >= (int)smenu.browser.dispentries)
      return;
    const t_centry *e = sdr_state->filefilter[sel];
    if (e->attr & AM_DIR) {
      art_load_fallback(e->fname, true);
      return;
    }
    art.isfile = true;
    art.size = e->filesize;
    char path[MAX_FN_LEN * 2];
    npf_snprintf(path, sizeof(path), "%s%s", smenu.browser.cpath, e->fname);
    art.play = playtime_get(playtime_key(path));
    uint8_t ver;
    uint32_t sz;
    if (art_read_header(path, art.code, &ver, &sz)) {
      art.code[4] = 0;
      art.hascode = true;
      art.save = art_save_type(art.code, ver);
      art.loaded = art_load_file(art.code);
    }
    if (!art.loaded)
      art_load_fallback(e->fname, false);
    return;
  }
  #ifdef SUPPORT_NORGAMES
  case MENUTAB_NORBROWSE: {
    const int sel = smenu.fbrowser.selector;
    if (sel < 0 || sel >= (int)smenu.fbrowser.maxentries)
      return;
    const t_flash_game_entry *e = &sdr_state->nordata.games[sel];
    art.isfile = true;
    art.size = e->numblks * NOR_BLOCK_SIZE;
    memcpy(art.code, &e->gamecode, 4);
    art.code[4] = 0;
    if (art_code_valid(art.code)) {
      art.hascode = true;
      art.save = GET_GATTR_SAVEM(e->gattrs);
      art.loaded = art_load_file(art.code);
    }
    if (!art.loaded)
      art_load_fallback("x.gba", false);
    return;
  }
  #endif
  }
}

static bool art_tab_selection(unsigned *key) {
  switch (smenu.menu_tab) {
  case MENUTAB_RECENT:    *key = art_make_key(MENUTAB_RECENT, smenu.recent.selector);   return true;
  case MENUTAB_ROMBROWSE: *key = art_make_key(MENUTAB_ROMBROWSE, smenu.browser.selector); return true;
  #ifdef SUPPORT_NORGAMES
  case MENUTAB_NORBROWSE: *key = art_make_key(MENUTAB_NORBROWSE, smenu.fbrowser.selector); return true;
  #endif
  }
  return false;
}

extern const uint16_t keyrep;

// Runs from the main loop between frames. Looks up the information and cover of the selected
// entry once the cursor rests (the D-pad let go, then a few frames). Returns true when the screen
// has to be redrawn.
static bool img_background(void);
bool menu_background(void) {
  if (img_background())
    return true;
  // Text reader auto page turn
  if (spop.pop_num == POPUP_TEXT && txt_auto && !tmenu.open && !spop.alert_msg &&
      frame_count - txt_autot >= txt_auto_s[txt_auto] * 60U) {
    txt_autot = frame_count;
    if (txt.next < txt.len)
      txt.top = txt.next;
    return true;
  }
  // The reading position is saved a while after the last page turn too (not only when the reader
  // is closed: the console may well be switched off while reading)
  if (spop.pop_num == POPUP_TEXT && (txt.top != txt_saved || txt_cfg_pack() != txt_cfg_saved) &&
      !tmenu.open && frame_count - txt_autot >= TXT_SAVE_IDLE) {
    txt_pos_save(txt.path, txt.top);
    txt_saved = txt.top;
    if (txt_cfg_pack() != txt_cfg_saved)
      txt_cfg_save(txt_cfg_saved = txt_cfg_pack());
    return false;
  }
  if (!menu_ready || !ui_art)
    return false;
  if (spop.pop_num || spop.qpop.message || spop.rtcpop.callback || spop.alert_msg)
    return false;

  unsigned key;
  if (!art_tab_selection(&key))
    return false;

  if (key != art.key) {
    art.key = key;
    art.resolved = false;
    art.since = frame_count;
    return false;
  }
  // Nothing is read while a direction is held (the list is scrolling): it starts once the key
  // is let go and the cursor rests
  if (curr_pressed_keys() & keyrep)
    art.since = frame_count;
  // Nor while the list still moves (a tab or folder slide, the scroll after a page turn): reading
  // the card stops the menu for a moment, on real cards long enough to see the animation stall
  const unsigned t = smenu.menu_tab;
  if (list_dx || (t < 3 && (listanim[t].sel.cur != listanim[t].sel.tgt ||
                            listanim[t].scr.cur != listanim[t].scr.tgt)))
    art.since = frame_count;
  if (art.resolved || frame_count - art.since < ART_DELAY_FRAMES)
    return false;

  art_lookup();
  art.resolved = true;
  return true;
}

// Shows a "loading" message right away (for operations that block for a while).
static void tile_commit(void);
void menu_render(unsigned fcnt);
void menu_flip();
static void show_loading(void) {
  if (!menu_ready)
    return;
  menu_render(0);
  volatile uint8_t *frame = &MEM_VRAM_U8[0xA000*framen];
  if (tilemode)
    tl_layer(TL_OVL);
  box_clipped(frame, 60, 180, 66, 94, FG_COLOR, HI_COLOR);
  draw_central_text(msgs[lang_id][MSG_LOADING], frame, SCREEN_WIDTH / 2, 72);
  if (tilemode) {
    tl_layer(TL_PAGE);
    tile_commit();
  }
  menu_flip();
}

// ---- Navigation sounds ------------------------------------------------------------------------
// Square wave (channel 2) tones, plus a noise click, with a few styles. Registers are written
// directly, a sound is a few milliseconds long.
enum { UiSndMove, UiSndOk, UiSndBack, UiSndTab };

typedef struct {
  uint16_t freq;     // Frequency register (2048 - 131072 / Hz), 0: noise click
  uint8_t duty;      // 0: 12.5%, 1: 25%, 2: 50%, 3: 75%
  uint8_t vol;       // Initial volume
  uint8_t step;      // Envelope decay step time (1/64 s per step)
  uint8_t len;       // Length data (sound lasts (64-len)/256 s), 0: until the envelope ends
} t_snd;

static const t_snd snd_tbl[3][4] = {
  // Soft: round 50% square, low notes, slow decay
  { {1849, 2, 6, 2, 0}, {1899, 2, 7, 3, 0}, {1825, 2, 6, 2, 0}, {1923, 2, 6, 2, 0} },
  // Retro: thin pulse waves, high notes, fast decay (chiptune)
  { {1923, 1, 8, 1, 0}, {1964, 1, 9, 1, 0}, {1881, 1, 8, 1, 0}, {1950, 1, 8, 1, 0} },
  // Crisp: noise click for moving, very short high ticks for the rest
  { {0, 0, 0, 0, 0},    {1985, 0, 9, 1, 58}, {1950, 0, 8, 1, 58}, {1964, 0, 8, 1, 58} },
};

static bool snd_on = false;
static uint8_t snd_cool;      // Frames until the next sound is allowed

static void ui_sound_stop(void) {
  REG_SOUNDCNT_X = 0;
  REG_SOUNDCNT_L = 0;
  snd_on = false;
}

static void ui_beep(unsigned ev) {
  if (!ui_sound || snd_cool)
    return;
  if (!snd_on) {
    REG_SOUNDCNT_X = 0x80;      // Master enable
    REG_SOUNDCNT_L = 0xFF77;    // All PSG channels, both sides, full volume
    REG_SOUNDCNT_H = 0x0002;    // PSG at 100%
    snd_on = true;
  }
  const t_snd *s = &snd_tbl[ui_sound - 1][ev];
  if (!s->freq) {
    REG_SOUND4CNT_L = (7 << 12) | (1 << 8) | 62;
    REG_SOUND4CNT_H = 0x8000 | 0x4000 | (6 << 4) | 1;
  } else {
    REG_SOUND2CNT_L = (s->vol << 12) | (s->step << 8) | (s->duty << 6) | s->len;
    REG_SOUND2CNT_H = 0x8000 | (s->len ? 0x4000 : 0) | s->freq;
  }
  snd_cool = 3;
}

// Called right before a game is launched: fade out and silence the interface sounds.
void ui_launch_hook(void) {
  ui_sound_stop();
  if (!ui_fx)
    return;
  fade_capture();
  for (unsigned l = 1; l <= 16; l++) {
    const unsigned f = frame_count;
    fade_apply(l);
    for (unsigned guard = 0; frame_count == f && guard < 2000000; guard++);
  }
}

void reload_theme(unsigned thnum) {
  // Palette 0..15 contains the main menu template colors
  MEM_PALETTE[FG_COLOR] = themes[thnum].fg_color;
  MEM_PALETTE[BG_COLOR] = themes[thnum].bg_color;
  MEM_PALETTE[FT_COLOR] = themes[thnum].ft_color;
  MEM_PALETTE[HI_COLOR] = themes[thnum].hi_color;
  // In-game menu palette
  MEM_PALETTE[IGM_PAL_FG] = themes[thnum].fg_color;
  MEM_PALETTE[IGM_PAL_BG] = themes[thnum].bg_color;
  MEM_PALETTE[IGM_PAL_HI] = themes[thnum].ft_color;
  MEM_PALETTE[IGM_PAL_SH] = themes[thnum].sh_color;
  MEM_PALETTE[IGM_PAL_BL] = themes[thnum].hi_blend;

  // Palette entries for icons and other objects
  MEM_PALETTE[256 + SEL_COLOR] = themes[thnum].hi_blend;
  MEM_PALETTE[SEL_COLOR] = themes[thnum].hi_color;     // List selection bar
  tl_pal_sync();
}

// Text reader: file name, encoding and position on top, the text, key hints at the bottom.
// START opens a menu (rotation, line spacing, night mode, auto page turn, go to, chapters,
// bookmarks). The page can be turned a quarter at a time (to read holding the console sideways):
// everything is drawn in "page" coordinates, text goes through a line buffer (16 rows of the page
// width) that is copied to the screen turned as needed, rectangles stay rectangles.

static inline unsigned txt_pw(void) { return (txt_rot & 1) ? SCREEN_HEIGHT : SCREEN_WIDTH; }
static inline unsigned txt_ph(void) { return (txt_rot & 1) ? SCREEN_WIDTH : SCREEN_HEIGHT; }
static inline unsigned txt_tw(void) { return txt_pw() - 2 * TXT_X; }        // Text width
static inline unsigned txt_rh(void) { return lay.rowh + txt_space_px[txt_space]; }
static inline unsigned txt_y0(void) { return txt_full ? 2 : lay.y0; }
static inline unsigned txt_fh(void) { return txt_full ? 0 : lay.footer_h; }
static inline unsigned txt_rows(void) { return (txt_ph() - txt_y0() - txt_fh()) / txt_rh(); }

static void txt_colors(void) {
  // Page, bars, text, highlight
  static const uint16_t pal[TXT_THEMES][4] = {
    { 0x7BDE, 0x6739, 0x0C63, 0x56B5 },     // Day: near white page, dark grey text
    { 0x0842, 0x14A5, 0x4E73, 0x2529 },     // Night: dark grey page, light grey text
    { 0x575D, 0x42D9, 0x0CC8, 0x471A },     // Parchment: yellowed paper, dark brown ink
    { 0x6FBE, 0x5F5B, 0x0C85, 0x637C },     // Book: cream paper, near black text
    { 0x67B9, 0x5734, 0x10C3, 0x5B56 },     // Eye care: pale green page, dark green text
    { 0x7FFF, 0x5EF7, 0x0000, 0x4210 },     // Unlit LCD (original GBA in daylight): white page, pure black text
    { 0x0000, 0x00A0, 0x23E8, 0x0940 },     // Terminal: black page, phosphor green text
    { 0x779F, 0x6F1E, 0x184A, 0x5E7C },     // Sakura: pink page, dark wine text
  };
  if (txt_theme < TXT_THEMES) {
    for (unsigned i = 0; i < 4; i++)
      MEM_PALETTE[248 + i] = pal[txt_theme][i];
    c_bg = 248; c_bar = 249; c_txt = 250; c_hi = 251;
  } else {
    c_bg = BG_COLOR; c_bar = FG_COLOR; c_txt = FT_COLOR; c_hi = HI_COLOR;
  }
}

// A rectangle of the page.
static void txt_rect(volatile uint8_t *frame, int lx, int ly, int w, int h, uint8_t color) {
  int x, y, fw, fh;
  switch (txt_rot) {
  case 0:  x = lx; y = ly; fw = w; fh = h; break;
  case 1:  x = SCREEN_WIDTH - (ly + h); y = lx; fw = h; fh = w; break;
  case 2:  x = SCREEN_WIDTH - (lx + w); y = SCREEN_HEIGHT - (ly + h); fw = w; fh = h; break;
  default: x = ly; y = SCREEN_HEIGHT - (lx + w); fw = h; fh = w; break;
  }
  for (int r = 0; r < fh; r++)
    span8(frame, y + r, x, x + fw, color);
}

// A rectangle with rounded corners (one page row at a time).
// Vertical clip of the page drawing (page rows [txc0, txc1)), for the rows gliding in the menu
static int txc0 = -1000, txc1 = 1000;

static void txt_round(volatile uint8_t *frame, int lx, int ly, int w, int h, uint8_t color) {
  for (int i = 0; i < h; i++) {
    if (ly + i < txc0 || ly + i >= txc1)
      continue;
    const int d = i < h - 1 - i ? i : h - 1 - i;
    const int ins = d < 4 ? round_inset[d] : 0;
    txt_rect(frame, lx + ins, ly + i, w - 2 * ins, 1, color);
  }
}

// Writes n pixels to a row of the screen (VRAM has no byte writes: odd ends are read-modify-write).
// Pixels of the line buffer that are not drawn (txl_key >= 0: text on top of what is there)
static int txl_key = -1;

static void put_span(volatile uint8_t *frame, int fy, int fx, const uint8_t *px, int n) {
  if (fy < 0 || fy >= SCREEN_HEIGHT || fx < 0 || fx + n > SCREEN_WIDTH || n <= 0)
    return;
  volatile uint16_t *row = (volatile uint16_t*)&frame[fy * SCREEN_WIDTH];
  if (txl_key >= 0) {
    for (int k = 0; k < n; k++, fx++)
      if (px[k] != txl_key)
        row[fx >> 1] = (fx & 1) ? (row[fx >> 1] & 0x00FF) | (px[k] << 8) : (row[fx >> 1] & 0xFF00) | px[k];
    return;
  }
  int i = 0;
  if (fx & 1) {
    row[fx >> 1] = (row[fx >> 1] & 0x00FF) | (px[0] << 8);
    fx++;
    i++;
  }
  if (!((uintptr_t)&px[i] & 1) && n - i >= 8) {      // (same alignment: the DMA copies the bulk)
    const int h = (n - i) >> 1;
    dma_memcpy16(&row[fx >> 1], &px[i], h);
    i += 2 * h;
    fx += 2 * h;
  }
  for (; i + 1 < n; i += 2, fx += 2)
    row[fx >> 1] = px[i] | (px[i + 1] << 8);
  if (i < n)
    row[fx >> 1] = (row[fx >> 1] & 0xFF00) | px[i];
}

static void txl_begin(uint8_t bg) {
  dma_memset16(txt_lbuf, dup8(bg), 16 * txt_pw() / 2);
}

static void txl_put(const char *s, unsigned x, unsigned maxw, uint8_t color) {
  char tmp[160];
  unsigned n = font_width_cap(s, maxw);
  if (n >= sizeof(tmp))
    n = sizeof(tmp) - 1;
  memcpy(tmp, s, n);
  tmp[n] = 0;
  font_row_mask = 0xFFFF;
  draw_text_idx8_bus16(tmp, &txt_lbuf[x], txt_pw(), color);
}

// Copies columns [x0, x1) of the line buffer to the page, the top of the text cell at ly. Only
// the rows of a text row are copied (cells overlap their neighbours a bit).
// Copies columns [x0, x1) of the line buffer (rows r0..r1-1) to a turned page: each column becomes
// a short screen row of m = r1 - r0 pixels starting at fx. Buffer pixel k of the screen row is at
// src + c + k * step. Runs from IWRAM in ARM mode (it is most of the time spent drawing a turned
// page); two columns are done at once (one halfword read gives a pixel of both) and the screen
// gets halfword writes.
ARM_CODE IWRAM_CODE NOINLINE
static void txl_turn(volatile uint8_t *frame, const volatile uint8_t *src, int step, int x0, int x1,
                     int fx, int m, bool cw) {
  for (int c = x0; c < x1; ) {
    const int pair = !(c & 1) && c + 1 < x1;            // Columns c and c + 1 share a halfword
    const int y0 = cw ? c : SCREEN_HEIGHT - 1 - c;      // Screen row of column c
    const int y1 = cw ? c + 1 : SCREEN_HEIGHT - 2 - c;
    volatile uint16_t *d0 = (volatile uint16_t*)&frame[y0 * SCREEN_WIDTH + (fx & ~1)];
    volatile uint16_t *d1 = (volatile uint16_t*)&frame[y1 * SCREEN_WIDTH + (fx & ~1)];
    const volatile uint8_t *p = src + c;
    int k = 0;
    unsigned lo0 = 0, lo1 = 0;
    if (fx & 1) {                                        // Odd start: the first pixel goes alone
      lo0 = *d0 & 0x00FF;
      if (pair)
        lo1 = *d1 & 0x00FF;
    }
    bool half = fx & 1;                                  // A low byte is waiting for its pair
    for (; k < m; k++, p += step) {
      unsigned v0, v1 = 0;
      if (pair) {
        const unsigned h = *(const volatile uint16_t*)p;
        v0 = h & 0xFF;
        v1 = h >> 8;
      } else
        v0 = *p;
      if (!half) {
        lo0 = v0;
        lo1 = v1;
        half = true;
      } else {
        *d0++ = lo0 | (v0 << 8);
        if (pair)
          *d1++ = lo1 | (v1 << 8);
        half = false;
      }
    }
    if (half) {                                          // Odd end: keep the pixel after it
      *d0 = (*d0 & 0xFF00) | lo0;
      if (pair)
        *d1 = (*d1 & 0xFF00) | lo1;
    }
    c += pair ? 2 : 1;
  }
}

static void txl_end(volatile uint8_t *frame, int ly, int x0, int x1) {
  const int pw = txt_pw(), b0 = (16 - lay.rowh) / 2, n = x1 - x0;
  int r0 = b0, r1 = b0 + lay.rowh;          // Rows of the buffer that are drawn (clipped)
  if (ly + r0 < txc0)
    r0 = txc0 - ly;
  if (ly + r1 > txc1)
    r1 = txc1 - ly;
  if (r1 <= r0)
    return;
  uint8_t px[SCREEN_WIDTH];
  if (txt_rot == 0 || txt_rot == 2) {
    for (int r = r0; r < r1; r++) {
      const uint8_t *src = &txt_lbuf[r * pw];
      if (txt_rot == 0)
        put_span(frame, ly + r, x0, &src[x0], n);
      else {
        for (int k = 0; k < n; k++)
          px[k] = src[x1 - 1 - k];
        put_span(frame, SCREEN_HEIGHT - 1 - (ly + r), pw - x1, px, n);
      }
    }
  } else if (txl_key < 0) {
    // Each column of the buffer is a (short) row on the screen
    const int m = r1 - r0;
    if (txt_rot == 1)
      txl_turn(frame, &txt_lbuf[(r1 - 1) * pw], -pw, x0, x1, SCREEN_WIDTH - (ly + r1), m, true);
    else
      txl_turn(frame, &txt_lbuf[r0 * pw], pw, x0, x1, ly + r0, m, false);
  } else {
    // (the same, with transparent pixels: the menu rows)
    const int m = r1 - r0;
    for (int c = x0; c < x1; c++) {
      for (int k = 0; k < m; k++)
        px[k] = (txt_rot == 1) ? txt_lbuf[(r1 - 1 - k) * pw + c] : txt_lbuf[(r0 + k) * pw + c];
      if (txt_rot == 1)
        put_span(frame, c, SCREEN_WIDTH - (ly + r1), px, m);
      else
        put_span(frame, SCREEN_HEIGHT - 1 - c, ly + r0, px, m);
    }
  }
}

// ---- Smooth scrolling of the reader --------------------------------------------------------------
// The lines of the text are drawn once into a canvas in the SDRAM, already turned the way the
// screen shows them (a band of txt_rh() positions along the scroll axis per line), and every frame
// shows a window of it: a line or a page then glides into place instead of jumping, and the frames
// in between only cost a copy. The canvas holds the page, the next one and the previous one (drawn
// a line or two per frame while nothing moves, so a page turn starts right away).
// Positions along the scroll axis are "virtual Y": line k covers [k * rh, (k + 1) * rh).
static inline uint32_t *cv_offp(int k) { return &cv.off[(unsigned)k % CV_NOFF]; }

// Canvas position of virtual Y
static inline int cv_vpos(int y) {
  const int m = y % cv.cap;
  return cv.sig > 0 ? m : cv.cap - 1 - m;
}

// Writes n bytes to a lane of the canvas from position v on (no wrap; b has the alignment of v).
// SDRAM: 16 bit writes, the odd ends keep the byte next to them.
static void cv_lane_put(volatile uint8_t *lane, int v, const uint8_t *b, int n) {
  if (v & 1) {
    volatile uint16_t *h = (volatile uint16_t*)&lane[v - 1];
    *h = (*h & 0x00FF) | (*b << 8);
    v++; b++; n--;
  }
  if (n >= 2)
    dma_memcpy16(&lane[v], b, n / 2);
  if (n & 1) {
    volatile uint16_t *h = (volatile uint16_t*)&lane[v + n - 1];
    *h = (*h & 0xFF00) | b[n - 1];
  }
}

// Draws line k (the text at off) on the canvas, returns where the next line starts.
SIZE_OPT static uint32_t cv_draw_line(int k, uint32_t off) {
  char line[TXT_LINE_MAX];
  txt_mem(true);
  const uint32_t next = off < txt.len ? txt_line(&txt_src, off, cv.tw, line) : txt.len;
  txt_mem(false);
  if (off >= txt.len)
    line[0] = 0;
  txl_begin(cv.bg);
  txl_put(line, TXT_X, cv.tw, cv.fg);

  // Buffer row of each row of the band (NULL: page color)
  const int rh = cv.rh, b0 = (16 - lay.rowh) / 2;
  const int dy = rh > lay.rowh ? (rh - lay.rowh) / 2 : 0;
  const uint8_t *src[24];
  for (int j = 0; j < rh && j < 24; j++) {
    const int r = j - dy + lay.cell_dy;
    src[j] = (r >= b0 && r < b0 + (int)lay.rowh) ? &txt_lbuf[r * cv.pw] : NULL;
  }
  const int y0 = k * rh;
  if (!cv.horiz) {
    uint8_t tmp[SCREEN_WIDTH] __attribute__((aligned(4)));
    for (int j = 0; j < rh; j++) {
      volatile uint8_t *d = &cv_mem[cv_vpos(y0 + j) * SCREEN_WIDTH];
      if (!src[j])
        dma_memset16(d, dup8(cv.bg), SCREEN_WIDTH / 2);
      else if (cv.rot == 0)
        dma_memcpy16(d, src[j], SCREEN_WIDTH / 2);
      else {
        for (int x = 0; x < SCREEN_WIDTH; x += 2) {     // (VRAM: halfword reads)
          const unsigned h = *(const volatile uint16_t*)&src[j][x];
          tmp[SCREEN_WIDTH - 1 - x] = h & 0xFF;
          tmp[SCREEN_WIDTH - 2 - x] = h >> 8;
        }
        dma_memcpy16(d, tmp, SCREEN_WIDTH / 2);
      }
    }
  } else {
    // Each screen row is a lane; the band is rh bytes of it (in canvas order). The bytes of a lane
    // are put together first (at the alignment of the lane), then copied with one DMA.
    const int v0 = cv.sig > 0 ? cv_vpos(y0) : cv_vpos(y0 + rh - 1);
    const int n1 = MIN(rh, cv.cap - v0), n2 = rh - n1;      // (the band can wrap)
    uint16_t hb[16];
    uint8_t *b = (uint8_t*)hb + (v0 & 1);
    for (int y = 0; y < SCREEN_HEIGHT; y++) {
      const int lx = cv.rot == 1 ? y : SCREEN_HEIGHT - 1 - y;
      const int hx = lx & ~1, sh = (lx & 1) * 8;
      for (int j = 0; j < rh; j++) {
        const uint8_t px = src[j] ? (*(const volatile uint16_t*)&src[j][hx] >> sh) & 0xFF : cv.bg;
        b[cv.sig > 0 ? j : rh - 1 - j] = px;
      }
      volatile uint8_t *lane = &cv_mem[y * cv.cap];
      cv_lane_put(lane, v0, b, n1);
      if (n2)
        cv_lane_put(lane, 0, b + n1, n2);
    }
  }
  return next;
}

// Starts the canvas anew with the page at top.
static void cv_reset(uint32_t top) {
  cv.k0 = cv.k1 = cv.ktop = CV_K0;
  *cv_offp(CV_K0) = top;
  anim_snap(&cv.pos, CV_K0 * cv.rh * 16);
  cv.gen++;
}

// Lines the canvas can hold
static inline int cv_maxlines(void) {
  return MIN(cv.cap / cv.rh - 1, CV_NOFF - 2);
}

// Draws one more line after the last one (false: none can be drawn without dropping line keep).
static bool cv_grow_fwd(int keep) {
  if (cv.k1 - cv.k0 >= cv_maxlines()) {
    if (cv.k0 >= keep)
      return false;
    cv.k0++;
  }
  *cv_offp(cv.k1 + 1) = cv_draw_line(cv.k1, *cv_offp(cv.k1));
  cv.k1++;
  return true;
}

// Draws the line before the first one (false: the text starts there, or line keep would go).
static bool cv_grow_back(int keep) {
  const uint32_t o = *cv_offp(cv.k0);
  if (o <= txt.start)
    return false;
  if (cv.k1 - cv.k0 >= cv_maxlines()) {
    if (cv.k1 <= keep + 1)
      return false;
    cv.k1--;
  }
  txt_mem(true);
  const uint32_t p = MAX(txt.start, txt_prev_line(&txt_src, o, cv.tw));
  txt_mem(false);
  cv.k0--;
  *cv_offp(cv.k0) = p;
  cv_draw_line(cv.k0, p);
  return true;
}

// Writes n halfwords made of the high byte of each halfword of s and the low byte of the next one
// (a copy of bytes that start at an odd address to an even one). From IWRAM in ARM mode: it copies
// the whole page whenever a turned page comes to rest at an odd position.
ARM_CODE IWRAM_CODE NOINLINE
static void cv_copy_odd(volatile uint16_t *d, const volatile uint16_t *s, int n) {
  unsigned prev = *s++;
  for (; n >= 2; n -= 2) {
    const unsigned a = *s++, b = *s++;
    *d++ = (prev >> 8) | (a << 8);
    *d++ = (a >> 8) | (b << 8);
    prev = b;
  }
  if (n)
    *d = (prev >> 8) | (*s << 8);
}

// Copies n bytes of a lane to a screen row (any alignment). VRAM and SDRAM: 16 bit writes.
static void cv_run(volatile uint8_t *row, int x, const volatile uint8_t *s, int n) {
  if (((uintptr_t)s ^ (uintptr_t)x) & 1) {
    // (different alignment, only when a move ends at an odd position: the bytes get shifted)
    if (x & 1) {
      volatile uint16_t *h = (volatile uint16_t*)&row[x & ~1];
      *h = (*h & 0x00FF) | (*s << 8);
      x++; s++; n--;
    }
    if (n >= 2)
      cv_copy_odd((volatile uint16_t*)&row[x], (const volatile uint16_t*)(s - 1), n / 2);
    if (n & 1) {
      volatile uint16_t *h = (volatile uint16_t*)&row[x + n - 1];
      *h = (*h & 0xFF00) | s[n - 1];
    }
    return;
  }
  if (x & 1) {
    volatile uint16_t *h = (volatile uint16_t*)&row[x & ~1];
    *h = (*h & 0x00FF) | (*s << 8);
    x++; s++; n--;
  }
  if (n >= 2)
    dma_memcpy16(&row[x], (const void*)s, n / 2);
  if (n & 1) {
    volatile uint16_t *h = (volatile uint16_t*)&row[x + n - 1];
    *h = (*h & 0xFF00) | s[n - 1];
  }
}

// Shows the window of the canvas that starts at virtual Y y on the page.
static void cv_show(volatile uint8_t *frame, int y) {
  const int ws = cv.sig > 0 ? cv_vpos(y) : cv_vpos(y + cv.R - 1);
  const int n1 = MIN(cv.R, cv.cap - ws), n2 = cv.R - n1;
  if (!cv.horiz) {
    dma_memcpy32(&frame[cv.ua * SCREEN_WIDTH], (const void*)&cv_mem[ws * SCREEN_WIDTH], n1 * SCREEN_WIDTH / 4);
    if (n2)
      dma_memcpy32(&frame[(cv.ua + n1) * SCREEN_WIDTH], (const void*)cv_mem, n2 * SCREEN_WIDTH / 4);
  } else {
    for (int r = 0; r < SCREEN_HEIGHT; r++) {
      const volatile uint8_t *lane = &cv_mem[r * cv.cap];
      cv_run(&frame[r * SCREEN_WIDTH], cv.ua, &lane[ws], n1);
      if (n2)
        cv_run(&frame[r * SCREEN_WIDTH], cv.ua + n1, lane, n2);
    }
  }
}

// A text row of the page: label on the left, value (optional) on the right, columns [x0, x1).
// Drawn on top of what is there (the menu window and its selection bar).
static void txt_row(volatile uint8_t *frame, int ly, int x0, int x1, const char *label, const char *value) {
  const unsigned vw = value ? font_width(value) : 0;
  const uint8_t key = c_txt ? 0 : 1;
  txl_begin(key);
  txl_put(label, x0 + 4, x1 - x0 - 8 - (vw ? vw + 6 : 0), c_txt);
  if (value)
    txl_put(value, x1 - 4 - vw, vw, c_txt);
  txl_key = key;
  txl_end(frame, ly, x0, x1);
  txl_key = -1;
}

static unsigned txt_pct(unsigned off) {
  return txt_percent(off - txt.start, txt.len > txt.start ? txt.len - txt.start : 1);
}

// True if the two lines start the same way (a table of contents line and its chapter heading:
// the contents line may have more after the title, page numbers and such).
SIZE_OPT static bool txt_same_start(unsigned a, unsigned b) {
  unsigned i = 0;
  while (txt_hd_space((const uint8_t*)&TXT_BUF[a], 12, &i));
  a += i;
  i = 0;
  while (txt_hd_space((const uint8_t*)&TXT_BUF[b], 12, &i));
  b += i;
  unsigned k = 0;
  for (; k < 48 && a + k < txt.len && b + k < txt.len; k++) {
    const uint8_t x = TXT_BUF[a + k], y = TXT_BUF[b + k];
    if (x == '\n' || x == '\r' || y == '\n' || y == '\r')
      break;
    if (x != y)
      return false;
  }
  return k >= 6;
}

// Headings found one after the other (no text in between) from TXT_CHAP[run]: a few of them are a
// chapter and its sections, all kept. Many are a table of contents: dropped, unless the last one
// is the first chapter itself (the contents were followed by the chapter heading right away).
SIZE_OPT static void txt_chap_run(int run) {
  if (txt_nchap - run < 5)
    return;
  const unsigned last = TXT_CHAP[txt_nchap - 1];
  const bool same = txt_same_start(TXT_CHAP[run], last);
  txt_nchap = run;
  if (same)
    TXT_CHAP[txt_nchap++] = last;
}

// Chapter list cache: /.superfw/txtidx/<hash of the path>.bin = { magic, text length, start, count,
// offsets }. It is only used while the length of the text is the same as when it was saved, so a
// changed file is scanned again.
#define TXTIDX_DIR      "/.superfw/txtidx"
#define TXTIDX_MAGIC    0x31584354     // "TCX1"

static void txt_idx_name(char *fn) {
  npf_snprintf(fn, 40, TXTIDX_DIR "/%08x.bin", (unsigned)txt_path_hash(txt.path));
}

SIZE_OPT static bool txt_idx_load(void) {
  char fn[40];
  txt_idx_name(fn);
  FIL fd;
  if (FR_OK != f_open(&fd, fn, FA_READ))
    return false;
  uint32_t h[4], buf[128];
  UINT rd;
  bool ok = FR_OK == f_read(&fd, h, sizeof(h), &rd) && rd == sizeof(h) &&
            h[0] == TXTIDX_MAGIC && h[1] == txt.len && h[2] == txt.start && h[3] <= TXT_CHAP_MAX;
  for (unsigned i = 0; ok && i < h[3]; i += 128) {
    const unsigned n = MIN(128U, h[3] - i);
    ok = FR_OK == f_read(&fd, buf, n * 4, &rd) && rd == n * 4;
    if (ok) {
      txt_mem(true);
      for (unsigned k = 0; k < n; k++)
        TXT_CHAP[i + k] = buf[k];
      txt_mem(false);
    }
  }
  f_close(&fd);
  if (ok)
    txt_nchap = h[3];
  return ok;
}

SIZE_OPT static void txt_idx_save(void) {
  char fn[40];
  txt_idx_name(fn);
  f_mkdir(TXTIDX_DIR);
  FIL fd;
  if (FR_OK != f_open(&fd, fn, FA_WRITE | FA_CREATE_ALWAYS))
    return;
  uint32_t h[4] = { TXTIDX_MAGIC, txt.len, txt.start, txt_nchap }, buf[128];
  UINT wr;
  bool ok = FR_OK == f_write(&fd, h, sizeof(h), &wr);
  for (unsigned i = 0; ok && i < (unsigned)txt_nchap; i += 128) {
    const unsigned n = MIN(128U, (unsigned)txt_nchap - i);
    txt_mem(true);
    for (unsigned k = 0; k < n; k++)
      buf[k] = TXT_CHAP[i + k];
    txt_mem(false);
    ok = FR_OK == f_write(&fd, buf, n * 4, &wr);
  }
  f_close(&fd);
}

SIZE_OPT static void txt_scan_chapters(void) {
  show_loading();
  if (txt_idx_load())
    return;
  txt_nchap = 0;
  bool body = true;                    // Some text since the last heading
  int run = 0;                         // First heading after the last text
  txt_mem(true);
  unsigned p = txt.start;
  while (p < txt.len && txt_nchap < TXT_CHAP_MAX) {
    uint8_t ln[64];
    unsigned n = 0, e = p;
    while (n < sizeof(ln) && p + n < txt.len && TXT_BUF[p + n] != '\n')
      ln[n] = TXT_BUF[p + n], n++;
    e = p + n;
    while (e < txt.len && TXT_BUF[e] != '\n')
      e++;
    if (txt_is_heading(ln, n, e - p)) {
      if (body)
        run = txt_nchap;
      TXT_CHAP[txt_nchap++] = p;
      body = false;
    } else {
      for (unsigned k = 0; k < n && !body; k++)
        body = ln[k] != ' ' && ln[k] != '\t' && ln[k] != '\r' && ln[k] != 0xE3 && ln[k] != 0x80;
      if (body)
        txt_chap_run(run);
    }
    p = e + 1;
  }
  if (!body)
    txt_chap_run(run);
  txt_mem(false);
  txt_idx_save();
}

SIZE_OPT static void txt_marks_load(void) {
  t_txtmarks recs[TXTMARKS_RECS];
  memset(&txt_marks, 0, sizeof(txt_marks));
  txt_marks.hash = txt_path_hash(txt.path);
  FIL fd;
  UINT rd = 0;
  if (!txt_file_open(&fd, TXTMARKS_FILE))
    return;
  if (FR_OK != f_read(&fd, recs, sizeof(recs), &rd))
    rd = 0;
  f_close(&fd);
  for (unsigned i = 0; i < rd / sizeof(t_txtmarks); i++)
    if (recs[i].hash == txt_marks.hash && recs[i].cnt <= TXT_NMARKS)
      txt_marks = recs[i];
}

// Saves the bookmarks of this file (first in the file, the other files after it).
SIZE_OPT static void txt_marks_save(void) {
  t_txtmarks recs[TXTMARKS_RECS + 1];
  FIL fd;
  UINT rd = 0;
  if (txt_file_open(&fd, TXTMARKS_FILE)) {
    if (FR_OK != f_read(&fd, &recs[1], TXTMARKS_RECS * sizeof(t_txtmarks), &rd))
      rd = 0;
    f_close(&fd);
  }
  unsigned cnt = 0;
  if (txt_marks.cnt)
    recs[cnt++] = txt_marks;
  for (unsigned i = 1; i <= rd / sizeof(t_txtmarks) && cnt < TXTMARKS_RECS; i++)
    if (recs[i].hash != txt_marks.hash)
      recs[cnt++] = recs[i];
  txt_file_save(TXTMARKS_FILE, recs, cnt * sizeof(t_txtmarks));
}

// The menu window, in the middle of the page (taller for the lists).
static void txt_menu_rect(int *mx, int *my, int *mw, int *mh, unsigned *rows) {
  const int pw = txt_pw(), ph = txt_ph();
  *mw = MIN(pw - 16, 192);
  *rows = tmenu.view ? (unsigned)(ph - 40) / lay.rowh : TmCNT;
  *mh = 8 + *rows * lay.rowh;
  *mx = (pw - *mw) / 2;
  *my = (ph - *mh) / 2;
}

static unsigned txt_list_len(void) {
  return tmenu.view == 1 ? (unsigned)MAX(0, txt_nchap) : 1 + txt_marks.cnt;
}

static void render_txt_menu(volatile uint8_t *frame) {
  int mx, my, mw, mh;
  unsigned rows;
  txt_menu_rect(&mx, &my, &mw, &mh, &rows);
  txt_round(frame, mx, my, mw, mh, c_bar);
  txt_round(frame, mx + 2, my + 2, mw - 4, mh - 4, c_bg);
  char tmp[TXT_LINE_MAX];

  // The selection bar glides to the selected row, the lists scroll smoothly
  static t_glide g_sel = { .key = -1 }, g_scr = { .key = -1 };
  const int rh = lay.rowh, top = my + 4, key = tmenu.view | txt_rot << 4;
  const int selc = glide(&g_sel, key, (tmenu.view ? tmenu.lsel : tmenu.sel) * rh);
  const int scrc = glide(&g_scr, key, tmenu.view ? tmenu.lscr * rh : 0);
  const unsigned base = scrc / rh, frac = scrc % rh;
  txc0 = top;
  txc1 = top + rows * rh;
  txt_round(frame, mx + 4, top + selc - scrc, mw - 8, rh, c_hi);

  for (unsigned i = 0; i <= rows; i++) {
    const int ry = top + i * rh - (int)frac;       // Top of the row
    const unsigned idx = base + i;
    if (tmenu.view ? idx >= txt_list_len() : idx >= TmCNT)
      break;
    const int ly = ry - (16 - rh) / 2;             // Text cell top
    char val[32];
    if (tmenu.view == 0) {
      const char *v = NULL;
      switch (idx) {
      case TmRot:   npf_snprintf(val, sizeof(val), "< %u\xc2\xb0 >", txt_rot * 90U); v = val; break;
      case TmSpace: npf_snprintf(val, sizeof(val), "< %s >", msgs[lang_id][MSG_TXM_SP0 + txt_space]); v = val; break;
      case TmTheme: npf_snprintf(val, sizeof(val), "< %s >", msgs[lang_id][MSG_TXM_TH0 + txt_theme]); v = val; break;
      case TmFull:  v = msgs[lang_id][txt_full ? MSG_KNOB_ENABLED : MSG_KNOB_DISABLED]; break;
      case TmAuto:
        if (txt_auto)
          npf_snprintf(val, sizeof(val), msgs[lang_id][MSG_TXM_SECS], txt_auto_s[txt_auto]);
        else
          npf_snprintf(val, sizeof(val), "< %s >", msgs[lang_id][MSG_TXM_OFF]);
        v = val;
        break;
      case TmJump:  npf_snprintf(val, sizeof(val), "< %u%% >", tmenu.pct); v = val; break;
      default:      v = "\xe2\x96\xb8"; break;     // ▸
      }
      static const uint16_t labels[TmCNT] = {
        MSG_TXM_ROT, MSG_TXM_SPACE, MSG_TXM_THEME, MSG_TXM_FULL, MSG_TXM_AUTO, MSG_TXM_JUMP, MSG_TXM_CHAP, MSG_TXM_MARKS,
      };
      txt_row(frame, ly, mx + 4, mx + mw - 4, msgs[lang_id][labels[idx]], v);
    }
    else if (tmenu.view == 1) {
      txt_mem(true);
      txt_line(&txt_src, TXT_CHAP[idx], mw - 24, tmp);
      txt_mem(false);
      txt_row(frame, ly, mx + 4, mx + mw - 4, tmp, NULL);
    }
    else if (idx == 0)
      txt_row(frame, ly, mx + 4, mx + mw - 4, msgs[lang_id][MSG_TXM_ADDMARK], NULL);
    else {
      const unsigned off = txt_marks.off[idx - 1];
      npf_snprintf(val, sizeof(val), "%u%%", txt_pct(off));
      txt_mem(true);
      txt_line(&txt_src, off, mw - 24 - font_width(val) - 6, tmp);
      txt_mem(false);
      txt_row(frame, ly, mx + 4, mx + mw - 4, tmp, val);
    }
  }
  txc0 = -1000;
  txc1 = 1000;
}

// ---- Image viewer ------------------------------------------------------------------------------
// Shows a picture: .bmp (1, 4, 8, 24 and 32 bit) or baseline .jpg (TJpgDec, progressive is not
// supported). Bigger ones are shrunk, small ones are enlarged by a whole factor. It works in the SDRAM (high 16MB, SD interface unmapped,
// 16 bit writes only): the file is copied there, decoded to BGR555, then to the 8 bit screen. The
// colors become the palette if there are few enough, otherwise a 6x6x6 cube with ordered dithering.
// The palette entries 20..239 are borrowed while the picture is shown (saved in the SDRAM).
#define IMG_MAXFILE   (4 * 1024 * 1024)                              // Biggest file (kept at the start of the buffer)
#define IMG_MAXPIX    (512 * 1024)                                   // Biggest decoded picture (pixels)
#define IMG_RGB       ((volatile uint16_t*)(TXT_BUF + 0x400000))     // Decoded picture (w1 x h1)
#define IMG_LUT       ((volatile uint16_t*)(TXT_BUF + 0x500000))     // BGR555 -> palette number + 1
#define IMG_SCR       ((volatile uint8_t*)(TXT_BUF + 0x510000))      // The 240x160 screen (palette numbers)
#define IMG_SAVED     ((volatile uint16_t*)(TXT_BUF + 0x520000))     // The palette of the menu
#define IMG_P8        ((volatile uint8_t*)(TXT_BUF + 0x530000))      // Original size: the picture in palette numbers
#define IMG_PAL0      20
#define IMG_NPAL      219
#define IMG_BORDER    239
#define IMG_PAN       32                                             // Pixels per press when panning
#define IMG_OVL       150                                            // Frames the info bar stays
#define IMG_SL_OUT    8                                              // Frames: the picture slides out
#define IMG_SL_IN     14                                             // Frames: the next one slides in
#define IMG_BOUNCE    12                                             // Frames: there is no other picture

// Going to the next picture, the one on screen slides out and the next one slides in (moving BG2
// with the hardware, so it costs nothing) while they are darkened a bit (BLDY).
static uint32_t img_fkey[2];     // What each frame buffer shows (original size), 0: redraw it

static struct {
  char path[MAX_FN_LEN];
  bool shown;                    // The palette is borrowed
  bool orig;                     // Original size (pan with the D-pad) instead of fit to the screen
  bool exact;                    // The palette has the colors of the picture
  bool help;                     // Key hints shown (the info bar stays)
  uint8_t rot;                   // Quarter turns clockwise
  unsigned len, w0, h0;          // Size of the file and of the picture in it
  unsigned sw, sh;               // Decoded size (before turning)
  unsigned w1, h1;               // Decoded size (turned)
  unsigned vx, vy;               // Top left of the part on screen (original size)
  unsigned idx, tot, ovl;        // Place in the folder, frames left of the info bar
  unsigned ps;                   // Row stride of IMG_P8
  bool p8;                       // Original size: IMG_P8 holds the picture
  t_anim ax, ay;                 // Original size: where the view glides to (1/16 pixels)
  int sdir;                      // Slide: -1 / 1 previous / next picture
  unsigned sph, st;              // Slide: 1 out, 2 loading, 3 in, 4 bounce; frames into it
  uint16_t pal[IMG_NPAL];
  uint16_t src[256];             // Palette of the file
  uint16_t row16[240];
  uint8_t row8[240];
  unsigned jpos;
  uint8_t pool[9000] __attribute__((aligned(4)));     // TJpgDec work area
} img __attribute__((aligned(4), section(".ewram")));

static inline unsigned ib(unsigned o) { return TXT_BUF[o]; }
static inline unsigned i16(unsigned o) { return ib(o) | ib(o + 1) << 8; }
static inline unsigned i32(unsigned o) { return i16(o) | i16(o + 2) << 16; }

static unsigned img_rgb(unsigned r, unsigned g, unsigned b) {
  return (r >> 3) | (g >> 3) << 5 | (b >> 3) << 10;
}

// The reduction (1, or 2/4/8 for JPEG) of a w x h picture: it fits the screen (turned as it is), or
// in original size has few enough pixels. 0: too big.
SIZE_OPT static unsigned img_scale(unsigned w, unsigned h, bool pow2) {
  const unsigned bw = (img.rot & 1) ? SCREEN_HEIGHT : SCREEN_WIDTH, bh = (img.rot & 1) ? SCREEN_WIDTH : SCREEN_HEIGHT;
  for (unsigned d = 1; d <= (pow2 ? 8 : 1024); d = pow2 ? d * 2 : d + 1) {
    const unsigned x = (w + d - 1) / d, y = (h + d - 1) / d;
    if (img.orig ? x * y <= IMG_MAXPIX : (x <= bw && y <= bh))
      return d;
  }
  return 0;
}

// Sets the decoded size (sw x sh), the turned one is w1 x h1.
static void img_size(unsigned sw, unsigned sh) {
  img.sw = sw;
  img.sh = sh;
  img.w1 = (img.rot & 1) ? sh : sw;
  img.h1 = (img.rot & 1) ? sw : sh;
}

// A decoded pixel, turned.
static void img_put(unsigned x, unsigned y, unsigned c) {
  unsigned nx, ny;
  switch (img.rot) {
  case 0:  nx = x; ny = y; break;
  case 1:  nx = img.sh - 1 - y; ny = x; break;
  case 2:  nx = img.sw - 1 - x; ny = img.sh - 1 - y; break;
  default: nx = y; ny = img.sw - 1 - x; break;
  }
  IMG_RGB[ny * img.w1 + nx] = c;
}

// BMP to BGR555 in IMG_RGB. Returns false if it is not supported.
SIZE_OPT static bool img_bmp(void) {
  const unsigned len = img.len;
  uint8_t hdr[BMP_HDR_LEN];
  const unsigned hl = MIN(len, (unsigned)BMP_HDR_LEN);
  for (unsigned i = 0; i < hl; i++)
    hdr[i] = ib(i);
  t_bmpinfo bi;
  if (!bmp_parse(hdr, hl, &bi))
    return false;
  const unsigned off = bi.off, bpp = bi.bpp, stride = bi.stride, w = bi.w, h = bi.h;
  if (off >= len || off + (unsigned long long)stride * h > len)
    return false;
  for (unsigned i = 0; i < bi.npal; i++) {
    const unsigned o = 14 + bi.dib + i * 4;
    if (o + 3 >= len)
      return false;
    img.src[i] = img_rgb(ib(o + 2), ib(o + 1), ib(o));
  }
  const unsigned d = img_scale(w, h, false);
  if (!d)
    return false;
  img.w0 = w;
  img.h0 = h;
  img_size((w + d - 1) / d, (h + d - 1) / d);
  for (unsigned y = 0; y < img.sh; y++) {
    const unsigned sy = y * d, row = bi.top ? sy : h - 1 - sy, base = off + row * stride;
    for (unsigned x = 0; x < img.sw; x++) {
      const unsigned sx = x * d;
      unsigned c;
      if (bpp == 24 || bpp == 32) {
        const unsigned o = base + sx * (bpp / 8);
        c = img_rgb(ib(o + bi.ro), ib(o + bi.go), ib(o + bi.bo));
      } else {
        const unsigned bit = sx * bpp, v = ib(base + bit / 8);
        c = img.src[(v >> (8 - bpp - (bit & 7))) & ((1U << bpp) - 1)];
      }
      img_put(x, y, c);
    }
  }
  return true;
}

static size_t jd_in(JDEC *jd, uint8_t *buf, size_t n) {
  (void)jd;
  if (n > img.len - img.jpos)
    n = img.len - img.jpos;
  if (buf)
    for (unsigned i = 0; i < n; i++)
      buf[i] = ib(img.jpos + i);
  img.jpos += n;
  return n;
}

static int jd_out(JDEC *jd, void *bm, JRECT *r) {
  (void)jd;
  const uint16_t *p = bm;
  const unsigned wd = r->right - r->left + 1;
  for (unsigned y = r->top; y <= r->bottom; y++, p += wd) {
    if (y >= img.sh || r->left >= img.sw)
      continue;
    const unsigned cnt = MIN(wd, img.sw - r->left);
    for (unsigned x = 0; x < cnt; x++)
      img_put(r->left + x, y, (p[x] & 31) | ((p[x] >> 6) & 31) << 5 | (p[x] >> 11) << 10);    // (this build of TJpgDec gives BGR565)
  }
  return 1;
}

// JPEG to BGR555 in IMG_RGB (shrunk by 2, 4 or 8 while decoding if it is too big)
SIZE_OPT static bool img_jpeg(void) {
  JDEC jd;
  img.jpos = 0;
  if (JDR_OK != jd_prepare(&jd, jd_in, img.pool, sizeof(img.pool), NULL))
    return false;
  const unsigned d = img_scale(jd.width, jd.height, true);
  unsigned s = 0;
  while ((1U << s) < d)
    s++;
  if (!d || !(jd.width >> s) || !(jd.height >> s))
    return false;
  img.w0 = jd.width;
  img.h0 = jd.height;
  img_size(jd.width >> s, jd.height >> s);
  return JDR_OK == jd_decomp(&jd, jd_out, s);
}

// 6x6x6 cube with an ordered dither (the position decides which way a color is rounded)
static unsigned img_dith(unsigned c, unsigned x, unsigned y) {
  static const uint8_t bay[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
  const unsigned t = bay[(y & 3) * 4 + (x & 3)];
  unsigned idx = 0;
  for (unsigned ch = 0; ch < 3; ch++) {
    unsigned l = ((((c >> (5 * ch)) & 31) * 165 >> 6) + t) >> 4;
    idx = idx * 6 + (l > 5 ? 5 : l);
  }
  return IMG_PAL0 + idx;
}

// The palette of IMG_RGB: its colors if there are few enough, otherwise the color cube
SIZE_OPT static void img_pal(void) {
  dma_memset16(IMG_LUT, 0, 32768);
  unsigned n = 0;
  img.exact = true;
  for (unsigned i = 0; i < img.w1 * img.h1; i++) {
    const unsigned c = IMG_RGB[i];
    if (!IMG_LUT[c]) {
      if (n >= IMG_NPAL) {
        img.exact = false;
        break;
      }
      img.pal[n] = c;
      IMG_LUT[c] = ++n;
    }
  }
  if (!img.exact)
    for (unsigned i = 0; i < 216; i++)
      img.pal[i] = ((i / 36) * 31 + 2) / 5 | ((i / 6 % 6) * 31 + 2) / 5 << 5 | ((i % 6) * 31 + 2) / 5 << 10;
}

// IMG_RGB to the screen: fit (enlarged by a whole factor if it is small) or original size, the
// part that starts at vx, vy
SIZE_OPT static void img_blit(void) {
  const unsigned w1 = img.w1, h1 = img.h1;
  unsigned k = 1;
  if (!img.orig) {
    k = SCREEN_WIDTH / w1;
    if (SCREEN_HEIGHT / h1 < k)
      k = SCREEN_HEIGHT / h1;
  }
  const unsigned fw = w1 * k, fh = h1 * k, vw = MIN(fw, SCREEN_WIDTH), vh = MIN(fh, SCREEN_HEIGHT);
  const unsigned ox = (SCREEN_WIDTH - vw) / 2, oy = (SCREEN_HEIGHT - vh) / 2;
  img.vx = MIN(img.vx, fw - vw);
  img.vy = MIN(img.vy, fh - vh);
  const unsigned vx = img.vx, vy = img.vy, x0 = k == 1 ? vx : vx / k;
  const unsigned span = (k == 1 ? vx + vw - 1 : (vx + vw - 1) / k) - x0 + 1;
  for (unsigned y = 0; y < SCREEN_HEIGHT; y++) {
    memset(img.row8, IMG_BORDER, sizeof(img.row8));
    if (y >= oy && y < oy + vh) {
      const unsigned sy = k == 1 ? y - oy + vy : (y - oy + vy) / k;
      dma_memcpy16(img.row16, (const void*)&IMG_RGB[sy * w1 + x0], span);
      for (unsigned x = 0; x < vw; x++) {
        const unsigned c = img.row16[(k == 1 ? vx + x : (vx + x) / k) - x0];
        img.row8[ox + x] = img.exact ? IMG_PAL0 + IMG_LUT[c] - 1 : img_dith(c, x, y);
      }
    }
    dma_memcpy16(&IMG_SCR[y * 240], img.row8, 120);
  }
}

// Original size: the whole picture to palette numbers, so moving around only copies (the dither
// follows the picture, it moves with it)
SIZE_OPT static void img_conv(void) {
  const unsigned w1 = img.w1;
  img.ps = (w1 + 1) & ~1u;
  for (unsigned y = 0; y < img.h1; y++)
    for (unsigned x0 = 0; x0 < w1; x0 += SCREEN_WIDTH) {
      const unsigned n = MIN((unsigned)SCREEN_WIDTH, w1 - x0);
      dma_memcpy16(img.row16, (const void*)&IMG_RGB[y * w1 + x0], n);
      for (unsigned x = 0; x < n; x++) {
        const unsigned c = img.row16[x];
        img.row8[x] = img.exact ? IMG_PAL0 + IMG_LUT[c] - 1 : img_dith(c, x0 + x, y);
      }
      if (n & 1)
        img.row8[n] = IMG_BORDER;
      dma_memcpy16(&IMG_P8[y * img.ps + x0], img.row8, (n + 1) / 2);
    }
}

// The largest left/top of the view (original size)
static unsigned img_maxvx(void) { return img.w1 > SCREEN_WIDTH ? img.w1 - SCREEN_WIDTH : 0; }
static unsigned img_maxvy(void) { return img.h1 > SCREEN_HEIGHT ? img.h1 - SCREEN_HEIGHT : 0; }

// Original size: the view at vx, vy from IMG_P8
static void img_show8(volatile uint8_t *frame) {
  const unsigned vw = MIN(img.w1, (unsigned)SCREEN_WIDTH), vh = MIN(img.h1, (unsigned)SCREEN_HEIGHT);
  const unsigned ox = (SCREEN_WIDTH - vw) / 2, oy = (SCREEN_HEIGHT - vh) / 2;
  if (vw < SCREEN_WIDTH || vh < SCREEN_HEIGHT)
    dma_memset16(frame, dup8(IMG_BORDER), SCREEN_WIDTH * SCREEN_HEIGHT / 2);
  for (unsigned y = 0; y < vh; y++)
    cv_run(&frame[(oy + y) * SCREEN_WIDTH], ox, &IMG_P8[(img.vy + y) * img.ps + img.vx], vw);
}

static void img_palette(bool show) {
  txt_mem(true);
  for (unsigned i = IMG_PAL0; i <= IMG_BORDER; i++) {
    uint16_t c;
    if (show)
      c = (i == IMG_BORDER) ? 0 : img.pal[i - IMG_PAL0];
    else
      c = IMG_SAVED[i];
    MEM_PALETTE[i] = fade_buf[i] = c;
  }
  txt_mem(false);
}

// Place of the picture in the folder listed by the file browser (index, count of pictures). The
// index of the entry in the browser is the return value, -1 if the folder is not that one.
static int img_where(void) {
  const char *name = file_basename(img.path);
  const unsigned dl = name - img.path;
  const int cnt = smenu.browser.dispentries;
  img.idx = img.tot = 0;
  if (strlen(smenu.browser.cpath) != dl || strncmp(img.path, smenu.browser.cpath, dl))
    return -1;
  int cur = -1;
  for (int i = 0; i < cnt; i++) {
    const t_centry *e = sdr_state->filefilter[i];
    const char *ext = find_extension(e->fname);
    if (!e->isdir && ext && img_ext(ext)) {
      img.tot++;
      if (!strcmp(e->fname, name)) {
        cur = i;
        img.idx = img.tot;
      }
    }
  }
  return cur;
}

static void image_close(void) {
  img.sph = 0;
  img_bgx = 0;
  img_dark = 0;
  if (img.shown)
    img_palette(false);
  img.shown = false;
  // The browser cursor goes to the last picture seen
  const int cur = img_where();
  if (cur >= 0) {
    smenu.browser.selector = cur;
    smenu.browser.seloff = MAX(0, cur - BROWSER_ROWS / 2);
  }
  spop.pop_num = POPUP_NONE;
}

// Decodes the file in SDRAM (turned, fit or original size) and shows it. False: it can not.
static bool image_decode(void) {
  txt_mem(true);
  bool ok = (ib(0) == 0xFF && ib(1) == 0xD8) ? img_jpeg() : img_bmp();
  if (ok) {
    img_pal();
    if (img.orig) {           // (the middle of the picture)
      img.vx = img.w1 / 2;
      img.vy = img.h1 / 2;
      img.vx = img.vx > SCREEN_WIDTH / 2 ? img.vx - SCREEN_WIDTH / 2 : 0;
      img.vy = img.vy > SCREEN_HEIGHT / 2 ? img.vy - SCREEN_HEIGHT / 2 : 0;
      img.vx = MIN(img.vx, img_maxvx());
      img.vy = MIN(img.vy, img_maxvy());
      anim_snap(&img.ax, img.vx * 16);
      anim_snap(&img.ay, img.vy * 16);
      img_conv();
    } else {
      img.vx = img.vy = 0;
      img_blit();
    }
    img.p8 = img.orig;
    img_fkey[0] = img_fkey[1] = 0;
  }
  txt_mem(false);
  return ok;
}

// Loads and shows a picture (the viewer is open already when going to the next one).
static void image_show(const char *fn) {
  FIL fd;
  bool ok = FR_OK == f_open(&fd, fn, FA_READ);
  if (ok) {
    uint8_t in[1024];
    UINT rd = 1;
    unsigned pos = 0;
    while (ok && rd) {
      if (FR_OK != f_read(&fd, in, sizeof(in), &rd) || pos + rd > IMG_MAXFILE)
        ok = false;
      else if (rd) {
        txt_mem(true);
        dma_memcpy16(&TXT_BUF[pos], in, (rd + 1) / 2);
        txt_mem(false);
        pos += rd;
      }
    }
    f_close(&fd);
    img.len = pos;
  }
  strbcpy(img.path, fn, sizeof(img.path));
  if (ok)
    ok = image_decode();
  if (!ok) {
    spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
    image_close();
    return;
  }
  img_where();
  img.ovl = IMG_OVL;
  if (!img.shown) {
    txt_mem(true);
    for (unsigned i = 0; i < 256; i++)
      IMG_SAVED[i] = MEM_PALETTE[i];
    txt_mem(false);
    img.shown = true;
  }
  img_palette(true);
  spop.pop_num = POPUP_IMAGE;
  spop.anim = 0;
}

static void image_open(const char *fn) {
  img.sph = 0;
  img.rot = 0;
  img.orig = false;
  img.help = false;
  show_loading();
  image_show(fn);
}

// The next (dir > 0) or previous picture of the folder that is listed in the file browser
static void image_nav(int dir) {
  const int cnt = smenu.browser.dispentries, cur = img_where();
  for (int n = 1; cur >= 0 && n < cnt; n++) {
    const t_centry *e = sdr_state->filefilter[(cur + dir * n + cnt * 2) % cnt];
    const char *ext = find_extension(e->fname);
    if (!e->isdir && ext && img_ext(ext)) {
      char path[MAX_FN_LEN];
      strcpy(path, smenu.browser.cpath);
      strcat(path, e->fname);
      img.orig = false;
      show_loading();
      image_show(path);
      return;
    }
  }
}

// Decodes the picture again (turned, other size) and shows it, or the part of it that is on screen
static void image_redo(void) {
  show_loading();
  if (!image_decode()) {
    spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
    image_close();
    return;
  }
  img_palette(true);
  img.ovl = IMG_OVL;
  spop.anim = 0;
}

// The slide to the next picture: where the picture is (BG2) and how dark
static void img_slide_step(void) {
  img_bgx = 0;
  img_dark = 0;
  if (!img.sph)
    return;
  render_busy = true;
  img.st += MIN(anim_frames, 2);
  if (img.sph == 1) {                    // Leaves (eases in)
    const int t = MIN(img.st, (unsigned)IMG_SL_OUT);
    img_bgx = img.sdir * SCREEN_WIDTH * t * t / (IMG_SL_OUT * IMG_SL_OUT);
    img_dark = 6 * t / IMG_SL_OUT;
    if (t >= IMG_SL_OUT)
      img.sph = 2;                       // (menu_background loads the next one)
  } else if (img.sph == 3) {             // Comes in from the other side (eases out)
    const int r = IMG_SL_IN - (int)MIN(img.st, (unsigned)IMG_SL_IN);
    img_bgx = -img.sdir * SCREEN_WIDTH * r * r * r / (IMG_SL_IN * IMG_SL_IN * IMG_SL_IN);
    img_dark = 6 * r / IMG_SL_IN;
    if (!r)
      img.sph = 0;
  } else if (img.sph == 4) {             // Nudges and comes back: nothing else to show
    const int t = MIN(img.st, (unsigned)IMG_BOUNCE);
    img_bgx = img.sdir * 16 * 4 * t * (IMG_BOUNCE - t) / (IMG_BOUNCE * IMG_BOUNCE);
    if (t >= IMG_BOUNCE)
      img.sph = 0;
  }
}

// Starts going to the previous (dir < 0) or next picture
static void img_slide(int dir) {
  img.sdir = dir;
  img.st = 0;
  if (!ui_anim)
    image_nav(dir);
  else
    img.sph = img.tot > 1 ? 1 : 4;
}

// The picture slid out: loads the next one (the screen stays black, but for "loading"), then it
// slides in
static void img_slide_load(void) {
  image_nav(img.sdir);
  img.st = 0;
  img.sph = spop.pop_num == POPUP_IMAGE ? 3 : 0;
  img_fkey[0] = img_fkey[1] = 0;
}

static bool img_background(void) {
  if (spop.pop_num != POPUP_IMAGE || img.sph != 2)
    return false;
  img_slide_load();
  return true;
}

static void render_image_popup(volatile uint8_t *frame) {
  img_slide_step();
  if (img.sph == 2) {
    dma_memset16(frame, dup8(IMG_BORDER), SCREEN_WIDTH * SCREEN_HEIGHT / 2);
    img_fkey[framen] = 0;
    return;
  }
  txt_mem(true);
  if (img.p8) {
    // Original size: the view glides (even positions while it moves: the copies stay fast)
    anim_step(&img.ax);
    anim_step(&img.ay);
    int vx = (img.ax.cur + 8) >> 4, vy = (img.ay.cur + 8) >> 4;
    if (img.ax.cur != img.ax.tgt && (vx & 1))
      vx += img.ax.tgt > img.ax.cur ? 1 : -1;
    img.vx = MIN((unsigned)MAX(vx, 0), img_maxvx());
    img.vy = MIN((unsigned)MAX(vy, 0), img_maxvy());
    const uint32_t key = 1 + img.vx + (img.vy << 15);
    if (img_fkey[framen] != key)
      img_show8(frame);
    img_fkey[framen] = key;
  } else
    dma_memcpy16(frame, (const void*)IMG_SCR, SCREEN_WIDTH * SCREEN_HEIGHT / 2);
  txt_mem(false);
  if (img.ovl) {
    img.ovl = img.ovl > anim_frames ? img.ovl - anim_frames : 0;
    render_busy = true;
  }
  if (!img.ovl && !img.help)
    return;
  img_fkey[framen] = 0;           // (the bars cover the picture)

  // Info bar on top, key hints at the bottom (drawn with the page of the reader at 0 degrees)
  const uint8_t rot = txt_rot;
  txt_rot = 0;
  c_bar = FG_COLOR;
  c_txt = FT_COLOR;
  char info[40], name[MAX_FN_LEN];
  npf_snprintf(info, sizeof(info), "%ux%u  %u/%u", img.w0, img.h0, img.idx, img.tot);
  strbcpy(name, file_basename(img.path), sizeof(name));
  const unsigned iw = font_width(info);
  txt_rect(frame, 0, 0, SCREEN_WIDTH, 16, c_bar);
  txl_begin(c_bar);
  txl_put(name, TXT_X, SCREEN_WIDTH - 3 * TXT_X - iw, c_txt);
  txl_put(info, SCREEN_WIDTH - TXT_X - iw, iw, c_txt);
  txl_end(frame, 0, 0, SCREEN_WIDTH);
  if (img.help) {
    const unsigned fh = lay.footer_h;
    txt_rect(frame, 0, SCREEN_HEIGHT - fh, SCREEN_WIDTH, fh, c_bar);
    txl_begin(c_bar);
    txl_put(msgs[lang_id][img.orig ? MSG_IMG_HINT2 : MSG_IMG_HINT], TXT_X, SCREEN_WIDTH - 2 * TXT_X, c_txt);
    txl_end(frame, SCREEN_HEIGHT - fh + (int)LIST_FOOTER_TXT_Y - (int)LIST_FOOTER_Y, 0, SCREEN_WIDTH);
  }
  txt_rot = rot;
}

// L/R: previous/next picture. A: fit to the screen / original size. SELECT: a quarter turn.
// START: key hints. D-pad: left/right previous/next picture, in original size it moves around.
static void keypress_popup_image(unsigned newkeys) {
  const unsigned dirs = KEY_BUTTUP | KEY_BUTTDOWN | KEY_BUTTLEFT | KEY_BUTTRIGHT;
  if (img.sph)
    return;                       // (going to the next picture)
  if (newkeys & KEY_BUTTSTA) {
    img.help = !img.help;
    img.ovl = img.help ? 0 : IMG_OVL;
  }
  else if (newkeys & KEY_BUTTSEL) {
    img.rot = (img.rot + 1) & 3;
    image_redo();
  }
  else if (newkeys & KEY_BUTTA) {
    img.orig = !img.orig;
    image_redo();
  }
  else if (newkeys & (KEY_BUTTL | KEY_BUTTR) || (!img.orig && (newkeys & dirs))) {
    if (newkeys & (KEY_BUTTLEFT | KEY_BUTTL))
      img_slide(-1);
    else if (newkeys & (KEY_BUTTRIGHT | KEY_BUTTR))
      img_slide(1);
  }
  else if (img.orig && (newkeys & dirs)) {
    // (it glides there, a held key keeps it going)
    const int s = IMG_PAN * 16;
    int x = img.ax.tgt, y = img.ay.tgt;
    if (newkeys & KEY_BUTTLEFT)
      x -= s;
    else if (newkeys & KEY_BUTTRIGHT)
      x += s;
    if (newkeys & KEY_BUTTUP)
      y -= s;
    else if (newkeys & KEY_BUTTDOWN)
      y += s;
    anim_to(&img.ax, MAX(0, MIN(x, (int)img_maxvx() * 16)));
    anim_to(&img.ay, MAX(0, MIN(y, (int)img_maxvy() * 16)));
  }
}

static void render_text_popup(volatile uint8_t *frame) {
  static const char * const encs[] = { "UTF-8", "UTF-16", "UTF-16", "GBK" };
  const unsigned pw = txt_pw(), ph = txt_ph(), fh = txt_fh(), rh = txt_rh();
  txt_colors();

  // The canvas starts anew when the layout or the colors change
  const unsigned rows = txt_rows(), A = txt_y0();
  if (!cv.ok || cv.rot != txt_rot || cv.space != txt_space || cv.theme != txt_theme ||
      cv.full != txt_full || cv.bg != c_bg || cv.fg != c_txt || cv.rh != (int)rh || cv.rows != (int)rows) {
    cv.ok = true;
    cv.rot = txt_rot;
    cv.space = txt_space;
    cv.theme = txt_theme;
    cv.full = txt_full;
    cv.bg = c_bg;
    cv.fg = c_txt;
    cv.horiz = txt_rot & 1;
    cv.sig = (txt_rot == 0 || txt_rot == 3) ? 1 : -1;
    cv.cap = cv.horiz ? CV_BYTES / SCREEN_HEIGHT : CV_BYTES / SCREEN_WIDTH;
    cv.rh = rh;
    cv.rows = rows;
    cv.tw = txt_tw();
    cv.pw = pw;
    cv.A = A;
    cv.R = rows * rh;
    const int ext = (int)(ph - fh);                     // (the text area ends at the key hints)
    cv.R = MIN(cv.R, ext - (int)A);
    cv.ua = cv.sig > 0 ? (int)A : (int)(cv.horiz ? SCREEN_WIDTH : SCREEN_HEIGHT) - (int)A - cv.R;
    cv_reset(txt.top);
    cv_buf[0].gen = cv_buf[1].gen = 0;
    cv_buf[0].bars = cv_buf[1].bars = 0;
  }

  // Where the page is now on the canvas (a line or a page away: it glides there)
  int k = cv.k0;
  while (k <= cv.k1 && *cv_offp(k) != txt.top)
    k++;
  if (k > cv.k1)
    cv_reset(txt.top);
  else
    cv.ktop = k;
  anim_to(&cv.pos, cv.ktop * cv.rh * 16);
  anim_step(&cv.pos);

  // The lines shown in this frame and the page (for txt.next) must be there
  int y = (cv.pos.cur + 8) >> 4;
  if (cv.horiz && cv.pos.cur != cv.pos.tgt) {
    // (while it moves, keep the canvas and the screen on the same byte alignment: fast copies)
    const int ws = cv.sig > 0 ? cv_vpos(y) : cv_vpos(y + cv.R - 1);
    if ((ws ^ cv.ua) & 1)
      y += (cv.pos.tgt > cv.pos.cur) ? 1 : -1;
  }
  const int kv0 = MIN(y / cv.rh, cv.ktop), kv1 = MAX((y + cv.R + cv.rh - 1) / cv.rh, cv.ktop + (int)rows) + 1;
  while (cv.k1 < kv1 && cv_grow_fwd(kv0)) ;
  while (cv.k0 > kv0 && cv_grow_back(kv1)) ;
  txt.next = *cv_offp(MIN(cv.ktop + (int)rows, cv.k1));

  // While nothing moves, draw the next page and the previous one ahead (a line per frame)
  if (cv.pos.cur == cv.pos.tgt && !tmenu.open) {
    const int keep0 = cv.ktop - (int)rows, keep1 = cv.ktop + 2 * (int)rows + 1;
    if (cv.k1 < keep1 && *cv_offp(cv.k1) < txt.len && cv_grow_fwd(cv.ktop))
      render_busy = true;
    else if (cv.k0 > keep0 && cv_grow_back(cv.ktop + (int)rows + 1))
      render_busy = true;
  }

  // The bars and the margins (only when they change: each frame buffer remembers what it shows)
  const uint8_t hint = tmenu.open && tmenu.view == 2;
  const unsigned pct = txt_pct(txt.top);
  const uint32_t bars = 1 + (hint | (cv.gen << 1));
  const bool full = cv_buf[framen].bars != bars;
  if (full) {
    dma_memset16(&frame[0], dup8(c_bg), SCREEN_WIDTH * SCREEN_HEIGHT / 2);
    cv_buf[framen].gen = 0;
  }
  if (!txt_full && (full || cv_buf[framen].pct != pct)) {
    {
      char info[24];
      npf_snprintf(info, sizeof(info), "%s  %u%%", encs[txt.enc & 3], pct);
      const unsigned iw = font_width(info);
      txt_rect(frame, 0, 0, pw, 16, c_bar);
      txl_begin(c_bar);
      txl_put(file_basename(txt.path), TXT_X, pw - 3 * TXT_X - iw, c_txt);
      txl_put(info, pw - TXT_X - iw, iw, c_txt);
      txl_end(frame, 0, 0, pw);

    }
    if (full) {
      txt_rect(frame, 0, ph - fh, pw, fh, c_bar);
      txl_begin(c_bar);
      txl_put(msgs[lang_id][hint ? MSG_TXM_MHINT : MSG_TXT_HINT], TXT_X, cv.tw, c_txt);
      txl_end(frame, ph - fh + (int)LIST_FOOTER_TXT_Y - (int)LIST_FOOTER_Y, 0, pw);
    }
  }
  cv_buf[framen].bars = bars;
  cv_buf[framen].pct = pct;

  // The text
  if (cv_buf[framen].gen != cv.gen || cv_buf[framen].y != y) {
    cv_show(frame, y);
    cv_buf[framen].gen = cv.gen;
    cv_buf[framen].y = y;
  }

  // Things drawn on top of the page: this frame buffer has to be drawn again afterwards
  if (tmenu.open || toast_msg || spop.alert_msg || spop.qpop.message)
    cv_buf[framen].bars = 0;
  if (tmenu.open)
    render_txt_menu(frame);
}

// Pop-ups drawn as a window on top of the page (the page is dimmed around them).
static bool popup_is_window(void) {
  return spop.pop_num == POPUP_FILE_MGR || spop.pop_num == POPUP_GBA_LOAD ||
         spop.pop_num == POPUP_FWFLASH || spop.pop_num == POPUP_SAVFILE
  #ifdef SUPPORT_NORGAMES
      || spop.pop_num == POPUP_GBA_NORWRITE || spop.pop_num == POPUP_GBA_NORLOAD
  #endif
      ;
}

static void popup_window_rect(int *l, int *t, int *r, int *b) {
  if (spop.pop_num == POPUP_FILE_MGR) {
    *l = FM_L; *t = FM_T; *r = FM_L + FM_W; *b = FM_B(filemgr_rows());
  } else if (spop.pop_num == POPUP_FWFLASH) {
    *l = FW_L; *t = FW_T; *r = FW_R; *b = FW_B;
  } else if (spop.pop_num == POPUP_SAVFILE) {
    *l = SV_L; *t = SV_T; *r = SV_R; *b = SV_B;
  } else {
    *l = GP_L; *t = GP_T; *r = GP_R; *b = GP_B;
  }
}

// Removes the page sprites (icons) that the window covers (the window shows sprites: its own).
static void drop_objs_in(int l, int t, int r, int b) {
  unsigned n = 0;
  for (unsigned i = 0; i < objnum; i++) {
    const int x = fobjs[i].x & 0x1FF, y = fobjs[i].y & 0xFF;
    if (x + 16 <= l || x >= r || y + 16 <= t || y >= b)
      fobjs[n++] = fobjs[i];
  }
  objnum = n;
}

static const struct {
  const t_mrender_fn render;
  const int max_submenu;
  const uint8_t cleft;          // Corner window: left edge (0 = full screen pop-up)
  const uint8_t ctop;           // Corner window: top edge
} popup_windows[] = {
  { render_gba_load_popup, GbaLoadCNT },
  { render_sav_menu_popup, 1 },
  { render_fw_flash_popup, 1 },
  { render_filemgr,        1 },
  #ifdef SUPPORT_NORGAMES
  { render_gba_norwrite,   GbaNorWrCNT },
  { render_gba_norload,    GbaNorLoadCNT },
  #endif
  { render_text_popup,     1 },
  { render_image_popup,    1 },
  { render_system,         1, SYS_LEFT, SW_TOP },
};

// ---- Video modes -----------------------------------------------------------------------------
// Tile mode: the menu. Bitmap mode: text reader, image viewer and the progress bars.
static void video_tiles(void) {
  tilemode = true;
  tl_stage_mem = sdr_state->tl_stage;
  REG_DISPCNT = 0x0040;            // Nothing but the (black) backdrop until the first frame is ready
  REG_BGxCNT(0) = TL_BG0CNT;
  REG_BGxCNT(1) = TL_BG1CNT;
  REG_BGxCNT(2) = TL_BG2CNT;
  for (unsigned i = 0; i < 4; i++) {
    REG_BGxHOFS(i) = 0;
    REG_BGxVOFS(i) = 0;
  }
  tl_reset_vram();
  tile_gfx_init();
  tl_pal_sync();
}

static void video_bitmap(void) {
  tilemode = false;
  REG_DISPCNT = 0x0044;            // Mode 4, nothing shown until the first frame is ready
  REG_BGxCNT(2) = 0;
  REG_BG2PA = 0x100;
  REG_BG2PB = 0;
  REG_BG2PC = 0;
  REG_BG2PD = 0x100;
  REG_BG2X = 0;
  REG_BG2Y = 0;
  REG_WIN0H = REG_WIN0V = REG_WIN1H = REG_WIN1V = 0;
  REG_WININ = 0x0404;
  REG_WINOUT = 0x0014;
  REG_BLDCNT = 0x1F40;
  REG_BLDALPHA = 0x0808;
  REG_BLDY = 0;
  dma_memset16(MEM_OAM, 0, 256);
}

static void tile_commit(void) {
  tl_commit(list_sp, list_vy0, list_on ? list_vy1 : -1);
}

// Switching tabs or folders slides the new list in (from the right when going forward/deeper,
// from the left when going back), fading it in.
static void list_transition(void) {
  static unsigned prev_tab = ~0U;
  static uint32_t prev_path;
  static unsigned prev_len;
  const unsigned tab = smenu.menu_tab;
  const char *cp = smenu.browser.cpath;
  uint32_t h = 2166136261U;
  unsigned len = 0;
  for (; cp[len]; len++)
    h = (h ^ (uint8_t)cp[len]) * 16777619U;

  int dir = 0;
  if (prev_tab != ~0U) {
    if (tab != prev_tab)
      dir = tab > prev_tab ? 1 : -1;
    else if (tab == MENUTAB_ROMBROWSE && h != prev_path)
      dir = len >= prev_len ? 1 : -1;
  }
  prev_tab = tab;
  prev_path = h;
  prev_len = len;

  // Ease out (cubic) over LT_FRAMES frames
  static int lt_dir;
  static unsigned lt_t;
  if (dir && ui_anim) {
    lt_dir = dir;
    lt_t = 0;
    // The new page takes a few frames to draw and its strips reach the VRAM as they are drawn:
    // hide the old list and the sprites (selection bar, icons) at once, they would show over the
    // new page until the next flip. The new list fades in anyway.
    REG_DISPCNT &= ~0x1400;
  } else if (lt_dir)
    lt_t += MIN(anim_frames, 2);  // Don't skip the slide after a slow load
  if (!ui_anim || lt_t >= LT_FRAMES)
    lt_dir = 0;
  if (lt_dir) {
    const int r = LT_FRAMES - lt_t;          // (LT_FRAMES .. 1)
    list_dx = lt_dir * LT_DIST * r * r * r / (LT_FRAMES * LT_FRAMES * LT_FRAMES);
    render_busy = true;
  } else
    list_dx = 0;
}

static void menu_render_tiles(unsigned fcnt) {
  volatile uint8_t *frame = MEM_VRAM_U8;      // (not used by the helpers in tile mode)
  tl_begin();
  tobjnum = 0;
  list_on = false;
  ovl_dy = 0;
  clip_y0 = 0;
  clip_y1 = SCREEN_HEIGHT;

  // The page: tab bar, the current list (or its empty state), the footer
  tl_layer(TL_PAGE);
  list_transition();
  tl_grad(0, SCREEN_WIDTH, 0, 15, TL_NIB_GLOSS, 4);                     // Glossy bar
  tl_grad(0, SCREEN_WIDTH, 15, 16, TL_NIB_EDGE, 1);                     // with an edge below
  render_tabbar(frame);
  tl_grad(0, SCREEN_WIDTH, 16, SCREEN_HEIGHT, TL_NIB_BGGRAD, 5);        // Soft background gradient
  static const t_mrender_fn renderfns[] = {
    render_recent,
    render_browser,
    #ifdef SUPPORT_NORGAMES
    render_flashbrowser,
    #endif
  };
  #ifdef EMU_SD
  const int pt0 = tl_prof_lines();
  #endif
  renderfns[smenu.menu_tab](frame);
  #ifdef EMU_SD
  TL_PROF(5, pt0);
  #endif
  smenu.anim_state += fcnt * animspd_lut[anim_speed];

  // The overlay: START window, pop-up windows, questions, alerts, toast
  tl_layer(TL_OVL);
  const bool small_win = popup_is_window();
  ovl_slide_ok = !small_win && !spop.qpop.message && !spop.rtcpop.callback && !spop.alert_msg && !toast_msg;
  render_system(frame);
  int wl = 0, wt = 0, wr = 0, wb = 0;       // Window 0: the window on top (no dim in it)
  const int wtop = SW_TOP + win_slide.cur / 16;
  if (wtop < SCREEN_HEIGHT - 2) {
    wl = SYS_LEFT; wt = wtop; wr = CW_RIGHT; wb = MIN(CW_BOTTOM, SCREEN_HEIGHT);
  }
  // A pop-up that opens takes a frame or two to draw and its strips reach the VRAM as they are
  // drawn: keep the overlay hidden until the flip shows it whole (no half drawn window).
  {
    static bool prev_pop;
    const bool pop = small_win || spop.qpop.message || spop.rtcpop.callback || spop.alert_msg;
    if (pop && !prev_pop && wtop >= SCREEN_HEIGHT - 2)   // (not over the START window)
      REG_DISPCNT &= ~0x0100;
    prev_pop = pop;
  }
  if (small_win) {
    popup_window_rect(&wl, &wt, &wr, &wb);
    drop_objs_in(wl, wt, wr, wb);
    popup_windows[spop.pop_num - 1].render(frame);
    pane_end();
    spop.anim += fcnt * animspd_lut[anim_speed];
  }
  if (spop.qpop.message && !spop.rtcpop.callback) {
    render_popupq(frame, fcnt);
    wl = QP_L; wt = qp_top; wr = QP_L + QP_W; wb = qp_bot;
  }
  if (spop.rtcpop.callback) {
    render_rtcpop(frame);
    wl = RT_L; wt = RT_T; wr = RT_R; wb = RT_B;
  }
  if (spop.alert_msg) {
    const unsigned lines = MIN(6U, wrapped_lines(spop.alert_msg, 196));
    const int h = lines * 16 + 16, top = SCREEN_HEIGHT / 2 - h / 2;
    draw_box_full(frame, 15, 227, top, top + h, FG_COLOR, HI_COLOR);
    draw_central_text_wrapped(spop.alert_msg, frame, SCREEN_WIDTH / 2, top + 8, 196);
    wl = 15; wt = top; wr = 227; wb = top + h;
  }
  render_toast(frame);
  update_effects();
  font_row_mask = 0xFFFF;
  tl_layer(TL_PAGE);

  // Windows: 0 is the window on top (effects off), 1 the list viewport (the list layer only shows
  // there).
  wl = MAX(wl, 0); wt = MAX(wt, 0); wr = MIN(wr, SCREEN_WIDTH); wb = MIN(wb, SCREEN_HEIGHT);
  if (wr > wl && wb > wt) {
    tl_regs.win0h = (wl << 8) | wr;
    tl_regs.win0v = (wt << 8) | wb;
  } else if (list_on && list_dx && list_vx1 < SCREEN_WIDTH) {
    // No pop-up: while the list slides, window 0 keeps it off the info panel
    tl_regs.win0h = (list_vx1 << 8) | SCREEN_WIDTH;
    tl_regs.win0v = (list_vy0 << 8) | list_vy1;
  } else {
    tl_regs.win0h = 0;
    tl_regs.win0v = 0;
  }
  if (list_on) {
    tl_regs.win1h = (0 << 8) | SCREEN_WIDTH;
    tl_regs.win1v = (list_vy0 << 8) | list_vy1;
  } else {
    tl_regs.win1h = 0;
    tl_regs.win1v = 0;
  }
  // While the START window slides (overlay scrolled), the overlay only shows in window 0: its
  // bottom rows would wrap around to the top of the screen otherwise.
  const unsigned ovl_off = ovl_dy ? 0x01 : 0;
  tl_regs.winin = (fade_level ? 0x3B : 0x1B) | ((0x3F & ~ovl_off) << 8);
  tl_regs.winout = (list_on ? 0x2B : 0x3F) & ~ovl_off;      // Outside of the viewport: no list, no sprites

  // A page that slides in (START window and pop-up tabs) is drawn where it rests and moved by the
  // hardware, like the lists: the overlay layer (BG0) is scrolled and only shows in window 0, where
  // what it shows comes from the page. Window 1 is the page (its uncovered part shows the backdrop,
  // the window color then). The rest of the overlay shows through BG3 (same map, not scrolled, not
  // darkened) and the list viewport becomes the sprite window (menu_flip()).
  int gdx, gcl, gcr, gy0, gy1;
  tl_regs.pane_dx = 0;
  if (!ovl_dy && !fade_level && tl_group(&gdx, &gcl, &gcr, &gy0, &gy1)) {
    tl_regs.pane_dx = gdx;
    tl_regs.win0h = ((gcl + MAX(gdx, 0)) << 8) | (gcr + MIN(gdx, 0));
    tl_regs.win0v = (gy0 << 8) | gy1;
    tl_regs.win1h = (gcl << 8) | gcr;
    tl_regs.win1v = (gy0 << 8) | gy1;
    tl_regs.winin = 0x0011 | (0x10 << 8);
    tl_regs.winout = ((list_on ? 0x2B : 0x3F) & ~0x01) | 0x08 | (list_on ? 0x3E << 8 : 0);
    tl_regs.objwin_y0 = list_on ? list_vy0 : 0;
    tl_regs.objwin_y1 = list_on ? list_vy1 : 0;
  }

  tile_commit();
}

// Renders the menu. Arg0 represents the frame count difference with the
// previous rendered frame (for animations and similar stuff).
void menu_render(unsigned fcnt) {
  anim_frames = fcnt > 6 ? 6 : fcnt;
  render_busy = false;
  render_serial++;
  objnum = 0;
  if (snd_cool) {
    snd_cool = snd_cool > anim_frames ? snd_cool - anim_frames : 0;
    render_busy = true;     // The cooldown counts rendered frames
  }

  const bool bitmap = spop.pop_num == POPUP_TEXT || spop.pop_num == POPUP_IMAGE;
  if (bitmap && tilemode)
    video_bitmap();
  else if (!bitmap && !tilemode)
    video_tiles();
  if (tilemode) {
    menu_render_tiles(fcnt);
    pane_dir = 0;
    return;
  }
  pane_dir = 0;
  volatile uint8_t *frame = &MEM_VRAM_U8[0xA000*framen];

  // (the reader and the picture viewer draw the whole screen, the reader only what changed)
  if (!bitmap) {
    // Render the tab menu on top (rows 0..15), highlighting the selected option
    dma_memset16(&frame[0], dup8(FG_COLOR), SCREEN_WIDTH*16/2);

    // Render the text tabs
    render_tabbar(frame);

    // Render the main area
    dma_memset16(&frame[16*SCREEN_WIDTH], dup8(BG_COLOR), SCREEN_WIDTH*(SCREEN_HEIGHT-16) / 2);
  }

  const bool small_win = popup_is_window();    // (drawn on top of the page)
  const bool fullscreen = spop.pop_num && spop.pop_num != POPUP_SYSTEM && !small_win;
  if (fullscreen) {
    anim_snap(&win_slide, SYS_WIN_H * 16);
    popup_windows[spop.pop_num - 1].render(frame);
    pane_end();
    spop.anim += fcnt * animspd_lut[anim_speed];
  } else {
    static const t_mrender_fn renderfns[] = {
      render_recent,
      render_browser,
      #ifdef SUPPORT_NORGAMES
      render_flashbrowser,
      #endif
    };
    renderfns[smenu.menu_tab](frame);
    smenu.anim_state += fcnt * animspd_lut[anim_speed];

    // The START window is drawn on top of the current page (it slides in and out)
    render_system(frame);
    if (small_win) {
      int l, t, r, b;
      popup_window_rect(&l, &t, &r, &b);
      drop_objs_in(l, t, r, b);
      popup_windows[spop.pop_num - 1].render(frame);
      pane_end();
      spop.anim += fcnt * animspd_lut[anim_speed];
    }
  }
  if (spop.qpop.message && !spop.rtcpop.callback)
    render_popupq(frame, fcnt);
  if (spop.rtcpop.callback)
    render_rtcpop(frame);

  // Window 1 hides the page sprites (selection bars, icons) behind the START window.
  const int wtop = SW_TOP + win_slide.cur / 16;
  REG_WININ = (img_dark || img_dark_on) ? 0x3434 : 0x0404;  // Only BG2 inside the windows (hides the page sprites)
  if (spop.rtcpop.callback) {
    REG_WIN1H = RT_R | (RT_L << 8);
    REG_WIN1V = RT_B | (RT_T << 8);
  } else if (spop.qpop.message) {
    REG_WIN1H = (QP_L + QP_W) | (QP_L << 8);
    REG_WIN1V = qp_bot | (qp_top << 8);
  } else if (small_win && !spop.rtcpop.callback) {
    int l, t, r, b;
    popup_window_rect(&l, &t, &r, &b);
    REG_WIN1H = r | (l << 8);
    REG_WIN1V = b | (t << 8);
    REG_WININ = 0x1404;    // The pop-up has sprites of its own (the covered page ones are dropped)
  } else if (wtop < SCREEN_HEIGHT - 2 && !spop.qpop.message && !spop.rtcpop.callback && !fullscreen) {
    REG_WIN1H = CW_RIGHT | (SYS_LEFT << 8);
    REG_WIN1V = CW_BOTTOM | (wtop << 8);
  } else {
    REG_WIN1H = 0;
    REG_WIN1V = 0;
  }

  // Render popup window. Use windowing to ensure the pop up is not covered by OBJs.
  if (spop.alert_msg) {
    // (long messages wrap, the box is as tall as they need)
    const unsigned lines = MIN(6U, wrapped_lines(spop.alert_msg, 196));
    const int h = lines * 16 + 16, top = SCREEN_HEIGHT / 2 - h / 2;
    draw_box_full(frame, 15, 227, top, top + h, FG_COLOR, HI_COLOR);
    draw_central_text_wrapped(spop.alert_msg, frame, SCREEN_WIDTH / 2, top + 8, 196);
    REG_WIN0H = 226 | (14 << 8);
    REG_WIN0V = (top + h) | (top << 8);
  } else {
    REG_WIN0H = 0;
    REG_WIN0V = 0;
  }

  render_toast(frame);
  update_effects();

  // Other code (boot messages, fatal errors) draws text without the clip
  font_row_mask = 0xFFFF;
}

void menu_flip() {
  if (tilemode) {
    tl_flush();
    unsigned n = 0;
    for (unsigned i = 0; i < objnum && n < 128; i++, n++) {
      MEM_OAM[n*4+0] = fobjs[i].y | 0x2000;
      MEM_OAM[n*4+1] = fobjs[i].x | ((fobjs[i].y & OBJ_SHAPE_WIDE) ? 0 : 0x4000);
      MEM_OAM[n*4+2] = fobjs[i].tn + 512;   // (the icons live at the same address as in mode 4)
    }
    for (unsigned i = 0; i < tobjnum && n < 128; i++, n++) {
      MEM_OAM[n*4+0] = tobjs[i].a0;
      MEM_OAM[n*4+1] = tobjs[i].a1;
      MEM_OAM[n*4+2] = tobjs[i].a2;
    }
    // The list viewport as the sprite window while a page slides (64x32 sprites, solid tiles)
    #define OBJWIN_TILE  416        // (sprite VRAM 0x3400, after the strip scratch, see tileui.c)
    if (tl_regs.pane_dx && tl_regs.objwin_y1 > tl_regs.objwin_y0) {
      static bool objwin_tiles;
      if (!objwin_tiles)
        dma_memset16((void*)(0x06010000 + OBJWIN_TILE * 32), 0x1111, 32 * 32 / 2);
      objwin_tiles = true;
      const int y0 = tl_regs.objwin_y0, y1 = tl_regs.objwin_y1;
      for (int y = y0; y < y1; y += 32)
        for (int x = 0; x < SCREEN_WIDTH && n < 128; x += 64, n++) {
          const int sy = MAX(y0, MIN(y, y1 - 32));
          MEM_OAM[n*4+0] = (sy & 0xFF) | 0x0800 | 0x4000;     // OBJ window, wide
          MEM_OAM[n*4+1] = x | 0xC000;                        // 64x32
          MEM_OAM[n*4+2] = OBJWIN_TILE;
        }
    }
    for (; n < 128; n++) {
      MEM_OAM[n*4+0] = 0x0200;       // Hidden
      MEM_OAM[n*4+1] = 0;
      MEM_OAM[n*4+2] = 0;
    }
    REG_BGxVOFS(2) = list_sp & 0x1FF;
    REG_BGxHOFS(2) = (unsigned)(-list_dx) & 0x1FF;
    REG_BGxVOFS(0) = (unsigned)(-ovl_dy) & 0x1FF;
    REG_BGxHOFS(0) = (unsigned)(-tl_regs.pane_dx) & 0x1FF;
    static uint16_t pal0;
    static bool pal0_set;
    if (tl_regs.pane_dx) {
      REG_BGxCNT(3) = TL_BG0CNT;
      REG_BGxHOFS(3) = 0;
      REG_BGxVOFS(3) = (unsigned)(-ovl_dy) & 0x1FF;
      if (!pal0_set)
        pal0 = MEM_PALETTE[0];
      pal0_set = true;
      MEM_PALETTE[0] = MEM_PALETTE[BG_COLOR];     // (backdrop)
    } else if (pal0_set) {
      MEM_PALETTE[0] = pal0;
      pal0_set = false;
    }
    REG_WIN0H = tl_regs.win0h;
    REG_WIN0V = tl_regs.win0v;
    REG_WIN1H = tl_regs.win1h;
    REG_WIN1V = tl_regs.win1v;
    REG_WININ = tl_regs.winin;
    REG_WINOUT = tl_regs.winout;
    REG_BLDCNT = tl_regs.pane_dx ? tl_regs.bldcnt & ~0x0008 : tl_regs.bldcnt;   // (BG3: not darkened)
    REG_BLDALPHA = tl_regs.bldalpha;
    REG_BLDY = tl_regs.bldy;
    REG_DISPCNT = 0x0040 | 0x0100 | 0x0200 | (list_on ? 0x0400 : 0) | 0x1000 | 0x6000 |
                  (tl_regs.pane_dx ? 0x0800 | (tl_regs.objwin_y1 ? 0x8000 : 0) : 0);
    return;
  }
  for (unsigned i = 0; i < objnum; i++) {
    MEM_OAM[i*4+0] = fobjs[i].y | 0x2000;  // Use 256 entries palette
    // Size 16x16 (square) or 16x8 (wide shape, size bits stay 0)
    MEM_OAM[i*4+1] = fobjs[i].x | ((fobjs[i].y & OBJ_SHAPE_WIDE) ? 0 : 0x4000);
    MEM_OAM[i*4+2] = fobjs[i].tn + 512;    // OBJ numbers start at 512 for Mode 4
  }
  dma_memset16(&MEM_OAM[objnum*4], 0, 256 - objnum*2);  // Clear unused objects
  REG_BG2X = spop.pop_num == POPUP_IMAGE ? (uint32_t)(img_bgx << 8) : 0;
  // (BG2 darkened, everywhere: in and out of the windows. The render that comes next leaves the
  // setup as it is while the frame on screen still uses it, it would change in the middle of it)
  if (spop.pop_num != POPUP_IMAGE)
    img_dark = 0;
  if (img_dark || img_dark_on) {
    REG_BLDCNT = 0x00C4;
    REG_BLDY = img_dark;
    REG_WININ = 0x3434;
    REG_WINOUT = 0x0034;
  }
  img_dark_on = img_dark;
  REG_DISPCNT = DISPCNT_BITMAP | (framen << 4);
  framen ^= 1;
}

// Applies the font size setting: the 12px font pack is the one copied to SDRAM at boot,
// the 10px one is bundled compressed (as the FNT1 asset) and gets unpacked over it.
// Changing the setting takes effect on the next boot.
static void ui_font_init() {
  lay = list_layout_12;
  #ifdef BUNDLE_FONT10
  if (font_size) {
    set_supercard_mode(MAPPED_SDRAM, true, false);
    const void *src = get_vfile_ptr("FNT1");
    if (src)
      apunpack16((const uint8_t*)src, (uint8_t*)ROM_FONTBASE_U8);
    set_supercard_mode(MAPPED_SDRAM, true, true);
    font_cache_flush();       // The glyph blocks moved
    if (src)
      lay = list_layout_10;
  }
  #endif
}

static uint32_t prev_keys;    // Keys seen on the last poll (defined below)

void menu_init(int sram_testres) {
  // Pick the font (and the list layout that goes with it) before drawing anything.
  ui_font_init();

  // Reset to ROM browser and SD card root.
  memset(&smenu, 0, sizeof(smenu));
  memset(&spop, 0, sizeof(spop));
  set_sync_selector();

  // Reset the file browser as well.
  strcpy(smenu.browser.cpath, "/");
  browser_reload();
  flashbrowser_reload();

  // Load recent ROMs (we could disable this for speed)
  recent_reload();

  reload_theme(menu_theme);

  smenu.menu_tab = MENUTAB_RECENT;

  // Load icons into VRAM
  dma_memcpy16(MEM_VRAM_OBJS, icons_img, sizeof(icons_img) / 2);
  dma_memcpy16(&MEM_PALETTE[256], icons_pal, sizeof(icons_pal) / 2);
  // Generate some icons (selector)
  dma_memset16(&MEM_VRAM_OBJS[63 * 256], dup8(SEL_COLOR), 256 / 2);

  // Further setup initial video regs. BG2 is setup in the bootloader already!
  REG_WININ  = 0x0404;     // Only BG2 is enabled in Win0 and Win1
  REG_WINOUT = 0x0014;     // BG2 and OBJ enabled outside of Win0 (menu_render adds effects for the dim)
  MEM_PALETTE[0] = 0;      // Black backdrop: the dim blends the page with it
  REG_WIN0H = 0;
  REG_WIN0V = 0;
  REG_WIN1H = 0;
  REG_WIN1V = 0;
  REG_DISPCNT |= 0x6000;   // Enable windows 0 and 1

  // Setup alpha blending for the selector knob
  REG_BLDCNT = 0x1F40;
  REG_BLDALPHA = 0x0808;  // 50% alpha

  // If there's a test result to report, create a popup
  if (sram_testres >= 0)
    spop.alert_msg = sram_testres ? msgs[lang_id][MSG_SRAMTST_FAIL] :
                                    msgs[lang_id][MSG_SRAMTST_OK];

  // Keys held while starting (like R for the default settings) must not count as presses.
  prev_keys = curr_pressed_keys();
  take_key_edges();

  // Colors of the tiles (palette bank TL_PALBANK): anything else draws like the text
  for (unsigned i = 0; i < 256; i++)
    tl_colormap(i, 3);
  tl_colormap(FG_COLOR, 1);
  tl_colormap(BG_COLOR, 2);
  tl_colormap(FT_COLOR, 3);
  tl_colormap(HI_COLOR, 4);
  tl_colormap(SEL_COLOR, 5);

  // Fade in from black (the brightness effect, see update_effects)
  menu_ready = true;
  if (ui_fx) {
    fade_capture();
    fade_level = 16;
  }
}

int movedir_up() {
  char *p = smenu.browser.cpath;
  p = &p[strlen(p)-1];

  if (p != smenu.browser.cpath) {
    do {
      p--;
      if (*p == '/') {
        p[1] = 0;   // Shorten the path here
        return 1;
      }
    } while (p != smenu.browser.cpath);
  }
  return 0;
}

// After flashing: option 0 (the default button) boots the new firmware from the flash.
static void fw_reboot_cb(bool back) {
  if (back)
    return;
  ui_launch_hook();
  set_supercard_mode(MAPPED_FIRMWARE, false, false);
  launch_reset(false, false);
}

void start_flash_update(const char *fn, unsigned fwsize, bool validate_superfw) {
  // We read the file into SDRAM, apply the update from there.
  FIL fd;
  FRESULT res = f_open(&fd, fn, FA_READ);
  if (res != FR_OK)
    spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRRD];
  else {
    // Loading file...
    spop.p.update.curr_state = FlashingLoading;
    menu_render(1); menu_flip();
    for (unsigned i = 0; i < fwsize; i += 4*1024) {
      UINT rdbytes;
      unsigned tord = fwsize >= i + 4*1024 ? 4*1024 : fwsize - i;
      uint32_t tmp[1024];
      if (FR_OK != f_read(&fd, tmp, tord, &rdbytes) || rdbytes != tord) {
        spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRRD];
        return;
      }
      // Copy (ensure aligned copy!)
      dma_memcpy32(&sdr_state->scratch[i], tmp, 1024);
    }
    spop.p.update.curr_state = FlashingChecking;
    menu_render(1); menu_flip();

    // Now proceed to validate the superfw if necessary.
    if (validate_superfw && !validate_superfw_variant(sdr_state->scratch))
      spop.alert_msg = msgs[lang_id][MSG_FWUP_BADFL];
    else if (validate_superfw && !validate_superfw_checksum(sdr_state->scratch, fwsize))
      spop.alert_msg = msgs[lang_id][MSG_FWUPD_BADCHK];
    else {
      // Can start the flashing!
      spop.p.update.curr_state = FlashingErasing;
      menu_render(1); menu_flip();

      bool erased_ok;
      #ifdef SUPPORT_NORGAMES
      if (flashinfo.blksize)
        erased_ok = flash_erase_sectors(ROM_FLASHFIRMW_ADDR, flashinfo.blksize,
                                        (fwsize + flashinfo.blksize - 1) / flashinfo.blksize);
      else
      #endif
        erased_ok = flash_erase_chip();

      if (!erased_ok)
        spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRCL];
      else {
        spop.p.update.curr_state = FlashingWriting;
        menu_render(1); menu_flip();

        bool programmed_ok;
        #ifdef SUPPORT_NORGAMES
        if (flashinfo.size && flashinfo.blksize && flashinfo.blkcount && flashinfo.blkwrite)
          programmed_ok = flash_program_buffered(ROM_FLASHFIRMW_ADDR, sdr_state->scratch, fwsize, flashinfo.blkwrite);
        else
        #endif
          programmed_ok = flash_program(ROM_FLASHFIRMW_ADDR, sdr_state->scratch, fwsize);

        if (!programmed_ok)
          spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRPG];
        else {
          if (!flash_verify(ROM_FLASHFIRMW_ADDR, sdr_state->scratch, fwsize))
            spop.alert_msg = msgs[lang_id][MSG_FWUP_ERRVR];
          else {
            // Done! Offer to boot the new firmware right away (default) or go back to the menu.
            spop.qpop.message = msgs[lang_id][MSG_FWUPD_DONE];
            spop.qpop.default_button = msgs[lang_id][MSG_BTN_REBOOT];
            spop.qpop.confirm_button = msgs[lang_id][MSG_BTN_BACK];
            spop.qpop.option = 0;
            spop.qpop.callback = fw_reboot_cb;
            spop.qpop.clear_popup_ok = false;
          }
        }
      }
    }
    spop.pop_num = 0;
  }
}

SIZE_OPT static void keypress_popup_loadgba(unsigned newkeys) {
  const unsigned maxm[] = {
    GBAInfoCNT,
    GBALdSetCNT,
    GBAPatchCNT,
  };
  unsigned maxsel = maxm[(int)spop.submenu];

  const int psel = spop.selector;
  if (newkeys & KEY_BUTTUP)
    spop.selector += maxsel - 1;
  if (newkeys & KEY_BUTTDOWN)
    spop.selector++;

  // Limit selector to its max value
  spop.selector %= maxsel;

  if (newkeys & KEY_BUTTLEFT) {
    if (spop.submenu == GbaLoadPopLoadS) {
      if (spop.selector == GBALdSetCheats)
        spop.p.load.l.use_cheats = !spop.p.load.l.use_cheats;
      if (spop.p.load.i.use_dsaving) {
        if (spop.selector == GBALdSetLoadP)
          spop.p.load.l.sram_load_type = (spop.p.load.l.sram_load_type + SaveLoadDSCNT - 1) % SaveLoadDSCNT;
      } else {
        if (spop.selector == GBALdSetLoadP)
          spop.p.load.l.sram_load_type = (spop.p.load.l.sram_load_type + SaveLoadCNT - 1) % SaveLoadCNT;
        else if (spop.selector == GBALdSetSaveP)
          spop.p.load.l.sram_save_type = (spop.p.load.l.sram_save_type + SaveCNT - 1) % SaveCNT;
      }
    }
    else if (spop.submenu == GbaLoadPopPatch) {
      if (spop.selector == GBALoadPatch)
        spop.p.load.i.patch_type = (spop.p.load.i.patch_type + PatchOptCNT - 1) % PatchOptCNT;
      else if (spop.selector == GBAInGameMen)
        spop.p.load.i.ingame_menu_enabled = !spop.p.load.i.ingame_menu_enabled;
      else if (spop.selector == GBASavePatch)
        spop.p.load.i.use_dsaving = !spop.p.load.i.use_dsaving;
      else if (spop.selector == GBARTCPatch)
        spop.p.load.i.rtc_patch_enabled = !spop.p.load.i.rtc_patch_enabled;
    }

    // Handle the different cases where the user attempts to select an invalid option.
    if (!spop.p.load.i.patches_cache_found && spop.p.load.i.patch_type == PatchEngine)
      spop.p.load.i.patch_type = PatchDatabase;  // Might be invalid, handled below.
    if (!spop.p.load.i.patches_datab_found && spop.p.load.i.patch_type == PatchDatabase)
      spop.p.load.i.patch_type = PatchNone;

    if (!dirsav_avail_sdram(&spop.p.load.i))
      spop.p.load.i.use_dsaving = false;

    // DirSav forces automatic saving
    if (spop.p.load.i.use_dsaving)
      spop.p.load.l.sram_save_type = SaveDirect;
    else if (spop.p.load.l.sram_save_type == SaveDirect)
      spop.p.load.l.sram_save_type = autosave_default ? SaveReboot : SaveDisable;

    // If DS is selected, do not allow manual mode.
    if (spop.p.load.l.sram_load_type == SaveLoadDisable && spop.p.load.i.use_dsaving)
      spop.p.load.l.sram_load_type = SaveLoadSav;
    // If no .sav is available, do not allow that option!
    if (spop.p.load.l.sram_load_type == SaveLoadSav && !spop.p.load.l.savefile_found)
      spop.p.load.l.sram_load_type = spop.p.load.i.use_dsaving ? SaveLoadReset : SaveLoadDisable;
  }
  if (newkeys & KEY_BUTTRIGHT) {
    if (spop.submenu == GbaLoadPopLoadS) {
      if (spop.selector == GBALdSetCheats)
        spop.p.load.l.use_cheats = !spop.p.load.l.use_cheats;
      if (spop.p.load.i.use_dsaving) {
        if (spop.selector == GBALdSetLoadP)
          spop.p.load.l.sram_load_type = (spop.p.load.l.sram_load_type + 1) % SaveLoadDSCNT;
      } else {
        if (spop.selector == GBALdSetLoadP)
          spop.p.load.l.sram_load_type = (spop.p.load.l.sram_load_type + 1) % SaveLoadCNT;
        else if (spop.selector == GBALdSetSaveP)
          spop.p.load.l.sram_save_type = (spop.p.load.l.sram_save_type + 1) % SaveCNT;
      }
    }
    else if (spop.submenu == GbaLoadPopPatch) {
      if (spop.selector == GBALoadPatch)
        spop.p.load.i.patch_type = (spop.p.load.i.patch_type + 1) % PatchOptCNT;
      else if (spop.selector == GBAInGameMen)
        spop.p.load.i.ingame_menu_enabled = !spop.p.load.i.ingame_menu_enabled;
      else if (spop.selector == GBASavePatch)
        spop.p.load.i.use_dsaving = !spop.p.load.i.use_dsaving;
      else if (spop.selector == GBARTCPatch)
        spop.p.load.i.rtc_patch_enabled = !spop.p.load.i.rtc_patch_enabled;
    }

    // If the database has no entry, then do not let the user select that mode.
    if (!spop.p.load.i.patches_datab_found && spop.p.load.i.patch_type == PatchDatabase)
      spop.p.load.i.patch_type = PatchEngine;  // Might be invalid, handled below.
    if (!spop.p.load.i.patches_cache_found && spop.p.load.i.patch_type == PatchEngine)
      spop.p.load.i.patch_type = PatchNone;

    if (!dirsav_avail_sdram(&spop.p.load.i))
      spop.p.load.i.use_dsaving = false;

    // DirSav forces automatic saving
    if (spop.p.load.i.use_dsaving)
      spop.p.load.l.sram_save_type = SaveDirect;
    else if (spop.p.load.l.sram_save_type == SaveDirect)
      spop.p.load.l.sram_save_type = autosave_default ? SaveReboot : SaveDisable;

    // If DS is selected, do not allow manual mode.
    if (spop.p.load.l.sram_load_type == SaveLoadDisable && spop.p.load.i.use_dsaving)
      spop.p.load.l.sram_load_type = SaveLoadSav;
    // If no .sav is available, do not allow that option!
    if (spop.p.load.l.sram_load_type == SaveLoadSav && !spop.p.load.l.savefile_found)
      spop.p.load.l.sram_load_type = SaveLoadReset;
  }

  // Disable ingame-menu if not available.
  if (!ingame_menu_avail_sdram(&spop.p.load.i))
    spop.p.load.i.ingame_menu_enabled = false;

  // If no RTC patches are available, force them to false.
  if (!rtcemu_avail(&spop.p.load.i))
    spop.p.load.i.rtc_patch_enabled = false;

  // Disable cheat loading if no cheats are avail, or IGM is disabled
  if (!spop.p.load.l.cheats_found || !spop.p.load.i.ingame_menu_enabled)
    spop.p.load.l.use_cheats = false;

  if (newkeys & KEY_BUTTA) {
    if (spop.submenu == GbaLoadPopLoadS && spop.selector == GBALdSetRTC && spop.p.load.i.rtc_patch_enabled) {
      void accept_rtc() {
        spop.p.load.l.rtcval = date2timestamp(&spop.rtcpop.val);
      }
      if (spop.p.load.i.rtc_patch_enabled) {
        timestamp2date(spop.p.load.l.rtcval, &spop.rtcpop.val);
        spop.rtcpop.callback = accept_rtc;
      }
    }
    else if (spop.submenu == GbaLoadPopPatch && spop.selector == GBAPatchGen) {
      generate_patches_progress(spop.p.load.i.romfn, spop.p.load.i.romfs);
      spop.alert_msg = msgs[lang_id][MSG_PATCHGEN_OK];
      // Try/Load the just-generated patches.
      spop.p.load.i.patches_cache_found = load_cached_patches(spop.p.load.i.romfn, &spop.p.load.i.patches_cache);
    }
    else if (spop.submenu == GbaLoadPopLoadS && spop.selector == GBALdRemember) {
      // Save settings to disk now!
      t_rom_load_settings ld_sett = {
        .patch_policy = spop.p.load.i.patch_type,
        .use_igm = spop.p.load.i.ingame_menu_enabled,
        .use_rtc = spop.p.load.i.rtc_patch_enabled,
        .use_dsaving = spop.p.load.i.use_dsaving
      };
      t_rom_launch_settings lh_sett = {
        .use_cheats = spop.p.load.l.use_cheats,
        .rtcts = spop.p.load.l.rtcval
      };

      save_rom_settings(spop.p.load.i.romfn, &ld_sett, &lh_sett);
      spop.alert_msg = msgs[lang_id][MSG_REMEMB_CFG_OK];
    }
    else if (GbaLoadPopInfo == spop.submenu) {
      show_loading();
      // Insert the ROM into the recent list (or move it around). Flush to disk!
      if (recent_menu)
        insert_recent_flush(spop.p.load.i.romfn, FLAG_RECENT_SD);

      // Honor load.patch_type.
      const t_patch *p = get_game_patch(&spop.p.load.i);
      EnumSavetype st = p ? p->save_mode : SaveTypeNone;

      // Prepare the savegame (load and store stuff, directsave...)
      t_dirsave_info dsinfo;
      unsigned errsave = prepare_savegame(
        spop.p.load.l.sram_load_type, spop.p.load.l.sram_save_type,
        st, &dsinfo, spop.p.load.l.savefn);
      if (errsave) {
        unsigned errmsg = (errsave == ERR_SAVE_BADSAVE)   ? MSG_ERR_SAVERD :
                          (errsave == ERR_SAVE_CANTALLOC) ? MSG_ERR_SAVEPR :
                          (errsave == ERR_SAVE_BADARG)    ? MSG_ERR_SAVEIT :
                                                            MSG_ERR_SAVEWR;
        spop.alert_msg = msgs[lang_id][errmsg];
        return;
      }

      t_rtc_info rtci = {
        .timestamp = spop.p.load.l.rtcval,
        .ts_step = rtcspeed_default
      };

      unsigned err = load_gba_rom(
        spop.p.load.i.romfn, spop.p.load.i.romfs,
        spop.p.load.l.sram_save_type == SaveDisable ? NULL : spop.p.load.l.savefn, p,
        spop.p.load.l.sram_save_type == SaveDirect ? &dsinfo : NULL,
        spop.p.load.i.ingame_menu_enabled,
        spop.p.load.i.rtc_patch_enabled ? &rtci : NULL,
        spop.p.load.l.use_cheats ? spop.p.load.l.cheats_size : 0,
        loadrom_progress);
      if (err) {
        // Show any errors that might have happened!
        spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
        // TODO: We cannot (in many cases) continue since we trash the SDRAM!
      }
    }
  }

  if (psel != spop.selector)
    spop.anim = 0;
}

static void keypress_popup_savefile(unsigned newkeys) {
  if (newkeys & KEY_BUTTUP)
    spop.selector = MAX(0, spop.selector - 1);
  if (newkeys & KEY_BUTTDOWN)
    spop.selector = MIN(SavMAX, spop.selector + 1);

  if (newkeys & KEY_BUTTA) {
    switch (spop.selector) {
    case SaveWrite:
      if (write_save_sram(spop.p.savopt.savfn))
        spop.alert_msg = msgs[lang_id][MSG_SAVOPT_MSG0];
      else
        spop.alert_msg = msgs[lang_id][MSG_SAVOPT_MSG_WERR];
      break;
    case SavLoad:
      if (load_save_sram(spop.p.savopt.savfn))
        show_toast(msgs[lang_id][MSG_SAVOPT_MSG1]);
      else
        spop.alert_msg = msgs[lang_id][MSG_SAVOPT_MSG_RERR];
      break;
    case SavClear:
      if (wipe_sav_file(spop.p.savopt.savfn))
        show_toast(msgs[lang_id][MSG_SAVOPT_MSG2]);
      else
        spop.alert_msg = msgs[lang_id][MSG_SAVOPT_MSG_WERR];
      break;
    case SavQuit:
      spop.pop_num = 0;
      break;
    };
  }
}

static void keypress_popup_flash(unsigned newkeys) {
  if ((curr_pressed_keys() & FLASH_GO_KEYS) == FLASH_GO_KEYS)
    start_flash_update(spop.p.update.fn, spop.p.update.fw_size, spop.p.update.issfw);
}

#ifdef SUPPORT_NORGAMES
SIZE_OPT static void keypress_popup_norwrite(unsigned newkeys) {
  if (newkeys & KEY_BUTTUP)
    spop.selector = MAX(0, spop.selector - 1);
  if (newkeys & KEY_BUTTDOWN)
    spop.selector = MIN(GBAPatchCNT - 1, spop.selector + 1);

  if (spop.submenu == GbaNorWrPatch) {
    if (newkeys & (KEY_BUTTLEFT|KEY_BUTTRIGHT)) {
      if (spop.selector == GBALoadPatch)
        spop.p.norwr.i.patch_type = (spop.p.norwr.i.patch_type +
                                     ((newkeys & KEY_BUTTRIGHT) ? 1 : PatchOptCNT - 1)) % PatchOptCNT;
      else if (spop.selector == GBAInGameMen)
        spop.p.norwr.i.ingame_menu_enabled = !spop.p.norwr.i.ingame_menu_enabled;
      else if (spop.selector == GBASavePatch)
        spop.p.norwr.i.use_dsaving = !spop.p.norwr.i.use_dsaving;
      else if (spop.selector == GBARTCPatch)
        spop.p.norwr.i.rtc_patch_enabled = !spop.p.norwr.i.rtc_patch_enabled;
    }

    if (newkeys & KEY_BUTTLEFT) {
      // Handle the different cases where the user attempts to select an invalid option.
      if (!spop.p.norwr.i.patches_cache_found && spop.p.norwr.i.patch_type == PatchEngine)
        spop.p.norwr.i.patch_type = PatchDatabase;  // Might be invalid, handled below.
      if (!spop.p.norwr.i.patches_datab_found && spop.p.norwr.i.patch_type == PatchDatabase)
        spop.p.norwr.i.patch_type = PatchNone;
    }
    if (newkeys & KEY_BUTTRIGHT) {
      // If the database has no entry, then do not let the user select that mode.
      if (!spop.p.norwr.i.patches_datab_found && spop.p.norwr.i.patch_type == PatchDatabase)
        spop.p.norwr.i.patch_type = PatchEngine;  // Might be invalid, handled below.
      if (!spop.p.norwr.i.patches_cache_found && spop.p.norwr.i.patch_type == PatchEngine)
        spop.p.norwr.i.patch_type = PatchNone;
    }

    // Disable certain features (depends on patch types)
    if (!dirsav_avail_flash(&spop.p.norwr.i))
      spop.p.norwr.i.use_dsaving = false;
    if (!ingame_menu_avail_flash(&spop.p.norwr.i))
      spop.p.norwr.i.ingame_menu_enabled = false;
    if (!rtcemu_avail(&spop.p.norwr.i))
      spop.p.norwr.i.rtc_patch_enabled = false;

    if ((newkeys & KEY_BUTTA) && spop.selector == GBAPatchGen) {
      generate_patches_progress(spop.p.norwr.i.romfn, spop.p.norwr.i.romfs);
      spop.alert_msg = msgs[lang_id][MSG_PATCHGEN_OK];
      // Try/Load the just-generated patches.
      spop.p.norwr.i.patches_cache_found = load_cached_patches(spop.p.norwr.i.romfn, &spop.p.norwr.i.patches_cache);
    }
  } else {
    if (newkeys & KEY_BUTTA) {
      // Check whether we have enough space.
      unsigned blkcnt = (spop.p.norwr.i.romfs + NOR_BLOCK_SIZE - 1) / NOR_BLOCK_SIZE;
      if (smenu.fbrowser.freeblks < blkcnt || smenu.fbrowser.maxentries + 1 >= FLASHG_MAXFN_CNT)
        spop.alert_msg = msgs[lang_id][MSG_ERR_NORSPC];
      else {
        const t_load_gba_info *info = &spop.p.norwr.i;
        const t_patch *p = get_game_patch(info);

        // Allocate the last entry for the new game.
        t_flash_game_entry ne = {
          .gamecode = *(uint32_t*)info->romh.gcode,
          .gamever = info->romh.version,
          .numblks = blkcnt,
          .gattrs = (info->use_dsaving         ? GATTR_SAVEDS : 0) |
                    (info->ingame_menu_enabled ? GATTR_IGM    : 0) |
                    (info->rtc_patch_enabled   ? GATTR_RTC    : 0) |
                    GATTR_SAVEM(p),
          .bnoffset = (uint8_t)(file_basename(info->romfn) - info->romfn),
          .entry_addr = ROM_ENTRYPOINT(info->romh)
        };
        memset(&ne.blkmap, 0, sizeof(ne.blkmap));
        strbcpy(ne.game_name, info->romfn, sizeof(ne.game_name));

        flashmgr_allocate_blocks(ne.blkmap, blkcnt, (t_reg_entry*)&sdr_state->nordata);

        // Go ahead and start the flasher-loader with patching support.
        unsigned errc = flash_gba_nor(info->romfn, info->romfs, &info->romh, p,
                                      info->use_dsaving, info->ingame_menu_enabled,
                                      info->rtc_patch_enabled,
                                      ne.blkmap, loadrom_progress,
                                      sdr_state->scratch, scratch_mem_size);
        if (errc)
          spop.alert_msg = msgs[lang_id][errc == ERR_LOAD_BADROM ? MSG_ERR_READ : MSG_ERR_NORUPD];
        else {
          // Now we can just write the metadata entry!
          memcpy32(&sdr_state->nordata.games[smenu.fbrowser.maxentries], &ne, sizeof(ne));
          sdr_state->nordata.gamecnt++;
          if (!flashmgr_store(ROM_FLASHMETA_ADDR, FLASH_METADATA_SIZE, (t_reg_entry*)&sdr_state->nordata))
            spop.alert_msg = msgs[lang_id][MSG_ERR_NORUPD];
          else {
            spop.alert_msg = msgs[lang_id][MSG_NOR_WROK];
            spop.pop_num = POPUP_NONE;
          }
        }

        flashbrowser_reload();
      }
    }
  }
}

SIZE_OPT static void keypress_popup_norload(unsigned newkeys) {
  if (newkeys & KEY_BUTTUP)
    spop.selector = MAX(0, spop.selector - 1);
  if (newkeys & KEY_BUTTDOWN)
    spop.selector = MIN(GBALdSetCNT - 1, spop.selector + 1);

  const t_flash_game_entry *e = spop.p.norld.e;
  bool uses_dsave = e->gattrs & GATTR_SAVEDS;
  bool uses_igm   = e->gattrs & GATTR_IGM;
  bool uses_rtc   = e->gattrs & GATTR_RTC;

  if (newkeys & KEY_BUTTLEFT) {
    if (spop.submenu == GbaNorLoad) {
      if (spop.selector == GBALdSetCheats)
        spop.p.norld.l.use_cheats = !spop.p.norld.l.use_cheats;
      if (uses_dsave) {
        if (spop.selector == GBALdSetLoadP)
          spop.p.norld.l.sram_load_type = (spop.p.norld.l.sram_load_type + SaveLoadDSCNT - 1) % SaveLoadDSCNT;
      } else {
        if (spop.selector == GBALdSetLoadP)
          spop.p.norld.l.sram_load_type = (spop.p.norld.l.sram_load_type + SaveLoadCNT - 1) % SaveLoadCNT;
        else if (spop.selector == GBALdSetSaveP)
          spop.p.norld.l.sram_save_type = (spop.p.norld.l.sram_save_type + SaveCNT - 1) % SaveCNT;
      }
    }

    // DirSav forces automatic saving
    if (uses_dsave)
      spop.p.norld.l.sram_save_type = SaveDirect;
    else if (spop.p.norld.l.sram_save_type == SaveDirect)
      spop.p.norld.l.sram_save_type = autosave_default ? SaveReboot : SaveDisable;

    // If DS is selected, do not allow manual mode.
    if (spop.p.norld.l.sram_load_type == SaveLoadDisable && uses_dsave)
      spop.p.norld.l.sram_load_type = SaveLoadSav;
    // If no .sav is available, do not allow that option!
    if (spop.p.norld.l.sram_load_type == SaveLoadSav && !spop.p.norld.l.savefile_found)
      spop.p.norld.l.sram_load_type = uses_dsave ? SaveLoadReset : SaveLoadDisable;
  }
  if (newkeys & KEY_BUTTRIGHT) {
    if (spop.submenu == GbaNorLoad) {
      if (spop.selector == GBALdSetCheats)
        spop.p.norld.l.use_cheats = !spop.p.norld.l.use_cheats;
      if (uses_dsave) {
        if (spop.selector == GBALdSetLoadP)
          spop.p.norld.l.sram_load_type = (spop.p.norld.l.sram_load_type + 1) % SaveLoadDSCNT;
      } else {
        if (spop.selector == GBALdSetLoadP)
          spop.p.norld.l.sram_load_type = (spop.p.norld.l.sram_load_type + 1) % SaveLoadCNT;
        else if (spop.selector == GBALdSetSaveP)
          spop.p.norld.l.sram_save_type = (spop.p.norld.l.sram_save_type + 1) % SaveCNT;
      }
    }

    // DirSav forces automatic saving
    if (uses_dsave)
      spop.p.norld.l.sram_save_type = SaveDirect;
    else if (spop.p.norld.l.sram_save_type == SaveDirect)
      spop.p.norld.l.sram_save_type = autosave_default ? SaveReboot : SaveDisable;

    // If DS is selected, do not allow manual mode.
    if (spop.p.norld.l.sram_load_type == SaveLoadDisable && uses_dsave)
      spop.p.norld.l.sram_load_type = SaveLoadSav;
    // If no .sav is available, do not allow that option!
    if (spop.p.norld.l.sram_load_type == SaveLoadSav && !spop.p.norld.l.savefile_found)
      spop.p.norld.l.sram_load_type = SaveLoadReset;
  }

  // Disable cheat loading if no cheats are avail, or IGM is disabled
  if (!spop.p.norld.l.cheats_found || !uses_igm)
    spop.p.norld.l.use_cheats = false;

  if (newkeys & KEY_BUTTA) {
    if (spop.submenu == GbaLoadPopInfo) {
      const int stype = GET_GATTR_SAVEM(e->gattrs);
      const EnumSavetype st = stype < 0 ? SaveTypeNone : stype;
      bool uses_dsave = e->gattrs & GATTR_SAVEDS;
      bool uses_igm   = e->gattrs & GATTR_IGM;
      bool uses_rtc   = e->gattrs & GATTR_RTC;

      show_loading();
      t_dirsave_info dsinfo;
      unsigned errsave = prepare_savegame(
        spop.p.norld.l.sram_load_type, spop.p.norld.l.sram_save_type,
        st, &dsinfo, spop.p.norld.l.savefn);
      if (errsave) {
        unsigned errmsg = (errsave == ERR_SAVE_BADSAVE)   ? MSG_ERR_SAVERD :
                          (errsave == ERR_SAVE_CANTALLOC) ? MSG_ERR_SAVEPR :
                          (errsave == ERR_SAVE_BADARG)    ? MSG_ERR_SAVEIT :
                                                            MSG_ERR_SAVEWR;
        spop.alert_msg = msgs[lang_id][errmsg];
        return;
      }
      t_rtc_info rtci = {
        .timestamp = spop.p.norld.l.rtcval,
        .ts_step = rtcspeed_default
      };

      if (recent_menu)
        insert_recent_flush(e->game_name, FLAG_RECENT_NOR);

      // TODO Handle errors, finish missing stuff.
      unsigned err = launch_gba_nor(
        e->game_name,
        spop.p.norld.l.sram_save_type == SaveDisable ? NULL : spop.p.norld.l.savefn,
        e->blkmap, e->numblks,
        uses_dsave ? &dsinfo : NULL,
        uses_rtc ? &rtci : NULL,
        uses_igm,
        spop.p.norld.l.use_cheats ? spop.p.norld.l.cheats_size : 0);
    }
    else if (spop.selector == GBALdRemember) {
      // Save settings to disk now!
      t_rom_load_settings ld_sett = {  // Use defaults in case it doesn't really exist
        .patch_policy = patcher_default,
        .use_igm = ingamemenu_default,
        .use_rtc = rtcpatch_default,
        .use_dsaving = autosave_prefer_ds
      };
      t_rom_launch_settings lh_sett = {
        .use_cheats = spop.p.norld.l.use_cheats,
        .rtcts = spop.p.norld.l.rtcval
      };

      // We load the loading settings to ensure we do not overwrite them.
      load_rom_settings(e->game_name, &ld_sett, NULL);
      save_rom_settings(e->game_name, &ld_sett, &lh_sett);
      spop.alert_msg = msgs[lang_id][MSG_REMEMB_CFG_OK];
    }
    else if (spop.selector == GBALdSetRTC) {
      void accept_rtc() {
        spop.p.norld.l.rtcval = date2timestamp(&spop.rtcpop.val);
      }
      if (uses_rtc) {
        timestamp2date(spop.p.norld.l.rtcval, &spop.rtcpop.val);
        spop.rtcpop.callback = accept_rtc;
      }
    }
  }
}
#endif

// Converts a text file to UTF-8 (GBK and UTF-16 ones), replacing it: the in-game reader only
// reads UTF-8. Written to a temporary file first, the original is only removed once that worked.
SIZE_OPT static void text_convert(const char *fn) {
  show_loading();
  unsigned len;
  bool trunc;
  const int enc = txt_load(fn, &len, &trunc);
  if (enc < 0) {
    spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
    return;
  }
  if (enc == TxtUTF8) {
    show_toast(msgs[lang_id][MSG_TXT_ISUTF8]);
    return;
  }
  if (trunc) {
    spop.alert_msg = msgs[lang_id][MSG_ERR_TOOBIG];
    return;
  }

  char tmpfn[MAX_FN_LEN + 8];
  npf_snprintf(tmpfn, sizeof(tmpfn), "%s.tmp", fn);
  FIL fd;
  bool ok = FR_OK == f_open(&fd, tmpfn, FA_WRITE | FA_CREATE_ALWAYS);
  if (ok) {
    for (unsigned p = 0; ok && p < len; ) {
      uint8_t buf[512];
      const unsigned n = MIN(len - p, sizeof(buf));
      txt_mem(true);
      for (unsigned i = 0; i < n; i++)
        buf[i] = TXT_BUF[p + i];
      txt_mem(false);
      UINT wr;
      ok = FR_OK == f_write(&fd, buf, n, &wr) && wr == n;
      p += n;
    }
    ok = (FR_OK == f_close(&fd)) && ok;
    if (ok)
      ok = FR_OK == f_unlink(fn) && FR_OK == f_rename(tmpfn, fn);
    else
      f_unlink(tmpfn);
  }

  if (ok) {
    show_toast(msgs[lang_id][MSG_TXT_CONVOK]);
    browser_reload();      // (the size changed)
  } else
    spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
}

SIZE_OPT static void keypress_popup_filemgr(unsigned newkeys) {
  if (newkeys & KEY_BUTTUP)
    spop.selector = MAX(0, spop.selector - 1);
  if (newkeys & KEY_BUTTDOWN)
    spop.selector = MIN((int)filemgr_rows() - 1, spop.selector + 1);

  if (newkeys & KEY_BUTTA) {
    t_centry *e = sdr_state->filefilter[smenu.browser.selector];
    switch (filemgr_opt(spop.selector)) {
    case FiMgrDelete:
      {
        void remove_file_action(bool confirm) {
          char tmpfn[MAX_FN_LEN];
          strcpy(tmpfn, smenu.browser.cpath);
          strcat(tmpfn, sdr_state->filefilter[smenu.browser.selector]->fname);

          if (confirm) {
            if (FR_OK != f_unlink(tmpfn))
              spop.alert_msg = msgs[lang_id][MSG_ERR_DELFILE];
            else
              spop.alert_msg = msgs[lang_id][MSG_OK_DELFILE];

            browser_reload();   // Force reload so the file disappears!
          }
        }
        spop.qpop.message = msgs[lang_id][MSG_Q0_DELFILE];
        spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
        spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
        spop.qpop.option = 0;
        spop.qpop.callback = remove_file_action;
        spop.qpop.clear_popup_ok = true;
      }
      break;
    case FiMgrHide:
      {
        char tmpfn[MAX_FN_LEN];
        strcpy(tmpfn, smenu.browser.cpath);
        strcat(tmpfn, sdr_state->filefilter[smenu.browser.selector]->fname);

        if (FR_OK == f_chmod(tmpfn, e->attr ^ AM_HID, AM_HID))
          e->attr ^= AM_HID;
        else
          spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
      }
      spop.pop_num = POPUP_NONE;
      break;

    case FiMgrToUTF8:
      {
        char path[MAX_FN_LEN];
        strcpy(path, smenu.browser.cpath);
        strcat(path, e->fname);
        spop.pop_num = POPUP_NONE;
        text_convert(path);
      }
      break;

    #ifdef SUPPORT_NORGAMES
    case FiMgrWriteNOR:
      if (e->filesize > MAX_GBA_ROM_SIZE)
        spop.alert_msg = msgs[lang_id][MSG_ERR_TOOBIG];
      else {
        char path[MAX_FN_LEN];
        strcpy(path, smenu.browser.cpath);
        strcat(path, e->fname);

        // Load default loading settings if any.
        t_rom_load_settings ld_sett = {
          .patch_policy = patcher_default,
          .use_igm = ingamemenu_default,
          .use_rtc = rtcpatch_default,
          .use_dsaving = autosave_prefer_ds
        };
        load_rom_settings(path, &ld_sett, NULL);
        show_loading();

        if (!prepare_gba_info(&spop.p.norwr.i, &ld_sett, path, e->filesize, false))
          spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
        else {
          spop.pop_num = POPUP_GBA_NORWRITE;
          spop.submenu = GbaLoadPopInfo;
          spop.selector = 0;
        }
      }
      break;
    #endif
    };
  }
}

static void keypress_menu_recent(unsigned newkeys) {
  if (smenu.recent.maxentries) {
    if (newkeys & KEY_BUTTUP)
      smenu.recent.selector = MAX(0, smenu.recent.selector - 1);
    else if (newkeys & KEY_BUTTDOWN)
      smenu.recent.selector = MIN(smenu.recent.maxentries - 1, smenu.recent.selector + 1);
    if (newkeys & KEY_BUTTLEFT) {
      smenu.recent.selector = MAX(0, smenu.recent.selector - RECENT_ROWS);
      smenu.recent.seloff   = MAX(0, smenu.recent.seloff - RECENT_ROWS);
    }
    else if (newkeys & KEY_BUTTRIGHT) {
      smenu.recent.selector = MIN(smenu.recent.maxentries - 1, smenu.recent.selector + RECENT_ROWS);
      smenu.recent.seloff   = MIN(smenu.recent.maxentries - 1, smenu.recent.seloff   + RECENT_ROWS);
    }
    if (newkeys & KEY_BUTTA) {
      t_rentry *e = &sdr_state->rentries[smenu.recent.selector];
      #ifdef SUPPORT_NORGAMES
      if (e->flags & FLAG_RECENT_NOR) {
        // Try to find the ROM in the current flash metadata.
        for (unsigned i = 0; i < sdr_state->nordata.gamecnt; i++) {
          const t_flash_game_entry *fe = &sdr_state->nordata.games[i];
          if (!strcmp(e->fpath, fe->game_name)) {
            browser_open_nor(fe);
            return;
          }
        }
        spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
      }
      else
      #endif
      {
        // stat() the file since we need the size, and validate that it exists!
        FILINFO info;
        FRESULT res = f_stat(e->fpath, &info);
        if (res == FR_OK)
          browser_open(e->fpath, info.fsize);
        else
          spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
      }
    }
    else if (newkeys & KEY_BUTTSEL) {
      void recent_del_cb(bool confirm) {
        if (confirm)
          delete_recent_flush(smenu.recent.selector);
      }
      spop.qpop.message = msgs[lang_id][MSG_Q4_DELREC];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = recent_del_cb;
      spop.qpop.clear_popup_ok = false;
    }
  }

  if (smenu.recent.selector < smenu.recent.seloff)
    smenu.recent.seloff = smenu.recent.selector;
  else if (smenu.recent.selector >= smenu.recent.seloff + RECENT_ROWS)
    smenu.recent.seloff = smenu.recent.selector - RECENT_ROWS + 1;
}

static void keypress_menu_browse(unsigned newkeys) {
  if (smenu.browser.dispentries) {
    // Move menu up and down
    if (newkeys & KEY_BUTTUP)
      smenu.browser.selector = MAX(0, smenu.browser.selector - 1);
    if (newkeys & KEY_BUTTDOWN)
      smenu.browser.selector = MIN(smenu.browser.dispentries - 1, smenu.browser.selector + 1);
    if (newkeys & KEY_BUTTLEFT) {
      smenu.browser.selector = MAX(0, smenu.browser.selector - BROWSER_ROWS);
      smenu.browser.seloff   = MAX(0, smenu.browser.seloff - BROWSER_ROWS);
    }
    if (newkeys & KEY_BUTTRIGHT) {
      smenu.browser.selector = MIN(smenu.browser.dispentries - 1, smenu.browser.selector + BROWSER_ROWS);
      smenu.browser.seloff   = MIN(smenu.browser.dispentries - 1, smenu.browser.seloff   + BROWSER_ROWS);
    }
    // Move into a new dir and/or open a file
    if (newkeys & KEY_BUTTA) {
      t_centry *e = sdr_state->filefilter[smenu.browser.selector];
      if (e->isdir) {
        strcat(smenu.browser.cpath, e->fname);
        strcat(smenu.browser.cpath, "/");
        // Push selector history and reset it in the new dir
        memmove(&smenu.browser.selhist[1], &smenu.browser.selhist[0],
                sizeof(smenu.browser.selhist) - sizeof(smenu.browser.selhist[0]));
        smenu.browser.selhist[0] = smenu.browser.selector;
        smenu.browser.selector = 0;
        browser_reload();
      } else {
        char path[MAX_FN_LEN];
        strcpy(path, smenu.browser.cpath);
        strcat(path, e->fname);
        browser_open(path, e->filesize);
      }
    }
    else if (newkeys & KEY_BUTTSEL) {
      // Shows a file management menu.
      spop.pop_num = POPUP_FILE_MGR;
      spop.anim = 0;
      spop.selector = 0;
    }
  }
  if (newkeys & KEY_BUTTB) {
    // Try to go up in the dir structure
    if (movedir_up()) {
      smenu.browser.selector = smenu.browser.selhist[0];
      memmove(&smenu.browser.selhist[0], &smenu.browser.selhist[1],
              sizeof(smenu.browser.selhist) - sizeof(smenu.browser.selhist[0]));
      browser_reload();
    }
  }

  // Selector was updated, figure out how we update the menu params so it
  // can be rendered properly.
  if (smenu.browser.selector < smenu.browser.seloff)
    smenu.browser.seloff = smenu.browser.selector;
  else if (smenu.browser.selector >= smenu.browser.seloff + BROWSER_ROWS)
    smenu.browser.seloff = smenu.browser.selector - BROWSER_ROWS + 1;
}

#ifdef SUPPORT_NORGAMES
static void keypress_menu_norbrowse(unsigned newkeys) {
  if (smenu.fbrowser.maxentries) {
    if (newkeys & KEY_BUTTUP)
      smenu.fbrowser.selector = MAX(0, smenu.fbrowser.selector - 1);
    if (newkeys & KEY_BUTTDOWN)
      smenu.fbrowser.selector = MIN(smenu.fbrowser.maxentries - 1, smenu.fbrowser.selector + 1);
    if (newkeys & KEY_BUTTLEFT) {
      smenu.fbrowser.selector = MAX(0, smenu.fbrowser.selector - NORGAMES_ROWS);
      smenu.fbrowser.seloff   = MAX(0, smenu.fbrowser.seloff - NORGAMES_ROWS);
    }
    if (newkeys & KEY_BUTTRIGHT) {
      smenu.fbrowser.selector = MIN(smenu.fbrowser.maxentries - 1, smenu.fbrowser.selector + NORGAMES_ROWS);
      smenu.fbrowser.seloff   = MIN(smenu.fbrowser.maxentries - 1, smenu.fbrowser.seloff   + NORGAMES_ROWS);
    }

    if (newkeys & KEY_BUTTA)
      browser_open_nor(&sdr_state->nordata.games[smenu.fbrowser.selector]);
    else if (newkeys & KEY_BUTTSEL) {
      // Prompt NOR entry deletion.
      void remove_nor_action(bool confirm) {
        if (!confirm)
          return;

        // Remove game entry, just memmove the other games on top.
        sdr_state->nordata.gamecnt--;
        memmove32(&sdr_state->nordata.games[smenu.fbrowser.selector],
                  &sdr_state->nordata.games[smenu.fbrowser.selector + 1],
                  (sdr_state->nordata.gamecnt - smenu.fbrowser.selector) * sizeof(t_flash_game_entry));

        // Go ahead and write a new metadata entry;
        if (!flashmgr_store(ROM_FLASHMETA_ADDR, FLASH_METADATA_SIZE, (t_reg_entry*)&sdr_state->nordata))
          spop.alert_msg = msgs[lang_id][MSG_ERR_NORUPD];
        flashbrowser_reload();   // Force list reload, free block calculation, etc.
      }
      spop.qpop.message = msgs[lang_id][MSG_Q5_DELNORG];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = remove_nor_action;
      spop.qpop.clear_popup_ok = true;
    }

    if (smenu.fbrowser.selector < smenu.fbrowser.seloff)
      smenu.fbrowser.seloff = smenu.fbrowser.selector;
    else if (smenu.fbrowser.selector >= smenu.fbrowser.seloff + NORGAMES_ROWS)
      smenu.fbrowser.seloff = smenu.fbrowser.selector - NORGAMES_ROWS + 1;
  }
}
#endif

SIZE_OPT static void keypress_menu_settings(unsigned newkeys) {
  // Up/Down move through the rows of the group (wrapping around), the window switches the group.
  // Every group remembers its own selected row.
  const unsigned rows = set_group_len(smenu.set.group) + 1;
  uint8_t *rowp = &smenu.set.idx[smenu.set.group];
  if (newkeys & KEY_BUTTUP)
    *rowp = *rowp ? *rowp - 1 : rows - 1;
  if (newkeys & KEY_BUTTDOWN)
    *rowp = (*rowp + 1 < rows) ? *rowp + 1 : 0;
  if (newkeys & (KEY_BUTTUP | KEY_BUTTDOWN)) {
    smenu.anim_state = 0;
    set_sync_selector();
  }
  if (newkeys & KEY_BUTTLEFT) {
    if (smenu.set.selector == SettHotkey)
      hotkey_combo = (hotkey_combo + hotkey_listcnt - 1) % hotkey_listcnt;
    else if (smenu.set.selector == SettSaveLoc)
      save_path_default = (save_path_default + SaveDirCNT - 1) % SaveDirCNT;
    #ifdef SUPPORT_NORGAMES
    else if (smenu.set.selector == SettSaveLocNOR)
      save_path_nor_default = (save_path_nor_default + SaveDirNORCNT - 1) % SaveDirNORCNT;
    #endif
    else if (smenu.set.selector == SettStateLoc)
      state_path_default = (state_path_default + StateDirCNT - 1) % StateDirCNT;
    else if (smenu.set.selector == SettSaveBkp)
      backup_sram_default = backup_sram_default ? backup_sram_default - 1 : 0;
    else if (smenu.set.selector == DefsPatchEng)
      patcher_default = (patcher_default + PatchTotalCNT - 1) % PatchTotalCNT;
    else if (smenu.set.selector == DefsRTCSpeed)
      rtcspeed_default = (rtcspeed_default + RTC_SPEED_CNT - 1) % RTC_SPEED_CNT;
  }
  if (newkeys & KEY_BUTTRIGHT) {
    if (smenu.set.selector == SettHotkey)
      hotkey_combo = (hotkey_combo + 1) % hotkey_listcnt;
    else if (smenu.set.selector == SettSaveLoc)
      save_path_default = (save_path_default + 1) % SaveDirCNT;
    #ifdef SUPPORT_NORGAMES
    else if (smenu.set.selector == SettSaveLocNOR)
      save_path_nor_default = (save_path_nor_default + 1) % SaveDirNORCNT;
    #endif
    else if (smenu.set.selector == SettStateLoc)
      state_path_default = (state_path_default + 1) % StateDirCNT;
    else if (smenu.set.selector == SettSaveBkp)
      backup_sram_default = MIN(MAX_BACKUP_CNT, backup_sram_default + 1);
    else if (smenu.set.selector == DefsPatchEng)
      patcher_default = (patcher_default + 1) % PatchTotalCNT;
    else if (smenu.set.selector == DefsRTCSpeed)
      rtcspeed_default = (rtcspeed_default + 1) % RTC_SPEED_CNT;
  }
  if (newkeys & KEY_BUTTLEFT) {
    if (smenu.set.selector == SettUiTheme)
      menu_theme = (menu_theme + THEME_COUNT - 1) % THEME_COUNT;
    else if (smenu.set.selector == SettUiASpd)
      anim_speed = anim_speed ? anim_speed - 1 : 0;
    else if (smenu.set.selector == SettUiLang)
      lang_id = (lang_id + LANG_COUNT - 1) % LANG_COUNT;
    else if (smenu.set.selector == SettUiSound)
      ui_sound = (ui_sound + 3) % 4;
  }
  if (newkeys & KEY_BUTTRIGHT) {
    if (smenu.set.selector == SettUiTheme)
      menu_theme = (menu_theme + 1) % THEME_COUNT;
    else if (smenu.set.selector == SettUiASpd)
      anim_speed = MIN(animspd_cnt - 1, anim_speed + 1);
    else if (smenu.set.selector == SettUiLang)
      lang_id = (lang_id + 1) % LANG_COUNT;
    else if (smenu.set.selector == SettUiSound)
      ui_sound = (ui_sound + 1) % 4;
  }
  if (newkeys & (KEY_BUTTLEFT | KEY_BUTTRIGHT)) {
    if (smenu.set.selector == SettUiHid) {
      hide_hidden ^= 1;
      browser_reload_filter();
    }
    #ifdef BUNDLE_FONT10
    else if (smenu.set.selector == SettUiFont)
      font_size ^= 1;
    #endif
    else if (smenu.set.selector == SettUiAnim)
      ui_anim ^= 1;
    else if (smenu.set.selector == SettUiFx)
      ui_fx ^= 1;
    else if (smenu.set.selector == SettUiArt)
      ui_art ^= 1;
    else if (smenu.set.selector == SettBootType)
      boot_bios_splash ^= 1;
    else if (smenu.set.selector == SettCheatEn)
      enable_cheats ^= 1;
    else if (smenu.set.selector == DefsGamMenu)
      ingamemenu_default ^= 1;
    else if (smenu.set.selector == DefsRTCEnb)
      rtcpatch_default ^= 1;
    else if (smenu.set.selector == DefsLoadPol)
      autoload_default ^= 1;
    else if (smenu.set.selector == DefsSavePol)
      autosave_default ^= 1;
    else if (smenu.set.selector == DefsPrefDS)
      autosave_prefer_ds ^= 1;
    else if (smenu.set.selector == SettFastSD)
      use_slowld ^= 1;
    else if (smenu.set.selector == SettFastEWRAM)
      use_fastew = fastew ? (use_fastew ^ 1) : 0;
    #ifdef SUPPORT_NORGAMES
    else if (smenu.set.selector == SettVerifyNOR)
      use_verify_nor ^= 1;
    #endif
  }

  if (newkeys & KEY_BUTTA && smenu.set.selector == DefsRTCVal) {
    void accept_rtc() {
      rtcvalue_default = date2timestamp(&spop.rtcpop.val);
    }
    timestamp2date(rtcvalue_default, &spop.rtcpop.val);
    spop.rtcpop.callback = accept_rtc;
  }
  if (newkeys & KEY_BUTTA && smenu.set.selector == SettSave) {
    show_loading();
    bool ok = save_settings();
    ok = save_ui_settings() && ok;
    if (ok)
      show_toast(msgs[lang_id][MSG_OK_SETSAVE]);
    else
      spop.alert_msg = msgs[lang_id][MSG_ERR_SETSAVE];
  }

  // Apply theme changes immediately
  reload_theme(menu_theme);
}

SIZE_OPT static void keypress_menu_tools(unsigned newkeys) {
  // (wraps around at the ends, like the other pages of the window)
  if (newkeys & KEY_BUTTUP)
    smenu.tools.selector = smenu.tools.selector ? smenu.tools.selector - 1 : ToolsMAX - 1;
  if (newkeys & KEY_BUTTDOWN)
    smenu.tools.selector = smenu.tools.selector + 1 < ToolsMAX ? smenu.tools.selector + 1 : 0;

  if (newkeys & KEY_BUTTA) {
    if (smenu.tools.selector == ToolsSDRAMTest) {
      // Performs a test on the SRAM/SDRAM, ensure they are fine.
      set_supercard_mode(MAPPED_SDRAM, true, false);

      if (sdram_test(loadrom_progress_abort))
        spop.alert_msg = msgs[lang_id][MSG_BAD_SDRAM];
      else
        spop.alert_msg = msgs[lang_id][MSG_GOOD_RAM];

      set_supercard_mode(MAPPED_SDRAM, true, true);
    }
    if (smenu.tools.selector == ToolsSRAMTest) {
      if (sram_test())
        spop.alert_msg = msgs[lang_id][MSG_BAD_SRAM];
      else
        spop.alert_msg = msgs[lang_id][MSG_GOOD_RAM];
    }
    else if (smenu.tools.selector == ToolsBatteryTest) {
      // Go ahead and fill in SRAM with a pattern.
      spop.qpop.message = msgs[lang_id][MSG_Q2_SRAMTST];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = sram_battery_test_callback;
      spop.qpop.clear_popup_ok = true;
    }
    else if (smenu.tools.selector == ToolsSDBench) {
      slowsd = use_slowld;
      int ret = sdbench_read(loadrom_progress_abort);
      slowsd = true;
      if (ret < 0)
        spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
      else {
        unsigned speed = 8*1024*1024 / (unsigned)ret;
        npf_snprintf(smenu.info.tstr, sizeof(smenu.info.tstr), msgs[lang_id][MSG_BENCHSPD], speed);
        spop.alert_msg = smenu.info.tstr;
      }
    }
    else if (smenu.tools.selector == ToolsFlashBak) {
      // Backup the flash contents to a file.
      if (dump_flashmem_backup())
        show_toast(msgs[lang_id][MSG_FLASH_READOK]);
      else
        spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];

      browser_reload();
    }
    #ifdef SUPPORT_NORGAMES
    else if (smenu.tools.selector == ToolsFlashClr) {
      void flash_clear_callback(bool confirm) {
        if (confirm) {
          // Delete all metadata (data is not really wiped, takes too long)
          if (flashmgr_wipe(ROM_FLASHMETA_ADDR, FLASH_METADATA_SIZE))
            spop.alert_msg = msgs[lang_id][MSG_NOR_CLOK];
          else
            spop.alert_msg = msgs[lang_id][MSG_ERR_NORUPD];

          flashbrowser_reload();     // Ensure we clear the NOR entries from RAM.
        }
      }
      // Prompt the user for clearing the memory.
      spop.qpop.message = msgs[lang_id][MSG_Q6_CLRNOR];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = flash_clear_callback;
      spop.qpop.clear_popup_ok = true;
    }
    #endif
    else if (smenu.tools.selector == ToolsReboot) {
      void reboot_callback(bool confirm) {
        if (confirm)
          fw_reboot_cb(false);     // Boots the firmware from the flash
      }
      spop.qpop.message = msgs[lang_id][MSG_Q_REBOOT];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = reboot_callback;
      spop.qpop.clear_popup_ok = true;
    }
  }
}

// Info tab: left/right switch the info panel, A toggles the temporary flashing permission.
SIZE_OPT static void keypress_menu_info(unsigned newkeys) {
  if (newkeys & KEY_BUTTRIGHT) {
    smenu.info.selector = (smenu.info.selector + 1) % 4;
    pane_dir = 1;
  }
  if (newkeys & KEY_BUTTLEFT) {
    smenu.info.selector = (smenu.info.selector + 3) % 4;
    pane_dir = -1;
  }
  if (newkeys & KEY_BUTTA)
    enable_flashing = !enable_flashing;
}

// The START window: L/R switch the tab, the keys of the tab go to the tab itself.
SIZE_OPT static void keypress_popup_system(unsigned newkeys) {
  if (newkeys & KEY_BUTTSTA) {
    spop.pop_num = POPUP_NONE;
    return;
  }
  if (newkeys & KEY_BUTTL) {
    smenu.sys_tab = (smenu.sys_tab + SysTabCNT - 1) % SysTabCNT;
    pane_dir = -1;
  }
  if (newkeys & KEY_BUTTR) {
    smenu.sys_tab = (smenu.sys_tab + 1) % SysTabCNT;
    pane_dir = 1;
  }
  if (newkeys & (KEY_BUTTL | KEY_BUTTR))
    smenu.anim_state = 0;
  newkeys &= ~(unsigned)(KEY_BUTTL | KEY_BUTTR);

  if (smenu.sys_tab < SetGrpCNT) {
    smenu.set.group = smenu.sys_tab;
    set_sync_selector();
    keypress_menu_settings(newkeys);
  }
  else if (smenu.sys_tab == SysTabTools)
    keypress_menu_tools(newkeys);
  else
    keypress_menu_info(newkeys);
}

// Text reader keys. The D-pad follows the page ("up" is up as the page is read). Reading: up/down
// one line, left/right and L/R one page, START opens the menu, B closes the reader. Menu: up/down
// pick, left/right change, A does it, START or B closes it (B goes back from the lists).
static void txt_open_menu(void) {
  tmenu.open = true;
  tmenu.view = 0;
  tmenu.pct = txt_pct(txt.top);
}

static void txt_go(unsigned off) {
  txt.top = (off < txt.start || off >= txt.len) ? txt.start : off;
  tmenu.open = false;
}

SIZE_OPT static void keypress_txt_menu(bool up, bool down, bool left, bool right, unsigned newkeys) {
  if (tmenu.view) {
    // Lists (chapters, bookmarks)
    int mx, my, mw, mh;
    unsigned rows;
    txt_menu_rect(&mx, &my, &mw, &mh, &rows);
    const int n = txt_list_len();
    if (newkeys & KEY_BUTTB) {
      tmenu.view = 0;
      return;
    }
    if (up)
      tmenu.lsel = MAX(0, tmenu.lsel - 1);
    if (down)
      tmenu.lsel = MIN(n - 1, tmenu.lsel + 1);
    if (left)
      tmenu.lsel = MAX(0, tmenu.lsel - (int)rows);
    if (right)
      tmenu.lsel = MIN(n - 1, tmenu.lsel + (int)rows);
    if (tmenu.lsel < tmenu.lscr)
      tmenu.lscr = tmenu.lsel;
    if (tmenu.lsel >= tmenu.lscr + (int)rows)
      tmenu.lscr = tmenu.lsel - rows + 1;

    if (tmenu.view == 1 && (newkeys & KEY_BUTTA) && n) {
      txt_mem(true);                   // (the chapter list is in the SDRAM)
      const unsigned off = TXT_CHAP[tmenu.lsel];
      txt_mem(false);
      txt_go(off);
    }
    else if (tmenu.view == 2 && (newkeys & KEY_BUTTA)) {
      if (tmenu.lsel == 0) {
        // Add one (the newest first; the oldest goes away when there are too many)
        bool dup = false;
        for (unsigned i = 0; i < txt_marks.cnt; i++)
          dup |= txt_marks.off[i] == txt.top;
        if (!dup) {
          memmove(&txt_marks.off[1], &txt_marks.off[0], (TXT_NMARKS - 1) * sizeof(uint32_t));
          txt_marks.off[0] = txt.top;
          txt_marks.cnt = MIN(TXT_NMARKS, txt_marks.cnt + 1);
          txt_marks_save();
        }
        tmenu.lsel = 1;
      }
      else
        txt_go(txt_marks.off[tmenu.lsel - 1]);
    }
    else if (tmenu.view == 2 && (newkeys & KEY_BUTTSEL) && tmenu.lsel > 0) {
      memmove(&txt_marks.off[tmenu.lsel - 1], &txt_marks.off[tmenu.lsel],
              (TXT_NMARKS - tmenu.lsel) * sizeof(uint32_t));
      txt_marks.cnt--;
      txt_marks_save();
      tmenu.lsel = MIN(tmenu.lsel, (int)txt_marks.cnt);
    }
    return;
  }

  if (newkeys & (KEY_BUTTB | KEY_BUTTSTA)) {
    tmenu.open = false;
    return;
  }
  if (up)
    tmenu.sel = (tmenu.sel + TmCNT - 1) % TmCNT;
  if (down)
    tmenu.sel = (tmenu.sel + 1) % TmCNT;
  const int d = right ? 1 : left ? -1 : 0;
  switch (tmenu.sel) {
  case TmRot:   txt_rot = (txt_rot + 4 + d) & 3; break;
  case TmSpace: txt_space = MAX(0, MIN(3, txt_space + d)); break;
  case TmTheme: txt_theme = (txt_theme + TXT_THEMES + 1 + (d ? d : (newkeys & KEY_BUTTA) ? 1 : 0)) % (TXT_THEMES + 1); break;
  case TmFull:  if (d || (newkeys & KEY_BUTTA)) txt_full = !txt_full; break;
  case TmAuto:  txt_auto = (txt_auto + 5 + d) % 5; txt_autot = frame_count; break;
  case TmJump:
    {
      int v = tmenu.pct + d + ((newkeys & KEY_BUTTR) ? 10 : 0) - ((newkeys & KEY_BUTTL) ? 10 : 0);
      tmenu.pct = MAX(0, MIN(100, v));
      if (newkeys & KEY_BUTTA) {
        const unsigned span = txt.len - txt.start;
        unsigned t = txt.start + (unsigned)((uint64_t)span * tmenu.pct / 100);
        txt_mem(true);
        // (100%: the last page, by going back a page from the end)
        if (t >= txt.len) {
          t = txt.len;
          for (unsigned i = 0; i < txt_rows() && t > txt.start; i++)
            t = txt_prev_line(&txt_src, t, txt_tw());
        } else
          t = txt_para_start(&txt_src, t, 4096);
        txt_mem(false);
        txt_go(t);
      }
    }
    break;
  case TmChap:
    if (newkeys & KEY_BUTTA) {
      if (txt_nchap < 0)
        txt_scan_chapters();
      if (!txt_nchap)
        show_toast(msgs[lang_id][MSG_TXM_NOCHAP]);
      else {
        // Start at the chapter being read
        tmenu.view = 1;
        tmenu.lsel = 0;
        txt_mem(true);
        for (int i = 0; i < txt_nchap; i++)
          if (TXT_CHAP[i] <= txt.top)
            tmenu.lsel = i;
        txt_mem(false);
        tmenu.lscr = MAX(0, tmenu.lsel - 2);
      }
    }
    break;
  case TmMarks:
    if (newkeys & KEY_BUTTA) {
      txt_marks_load();
      tmenu.view = 2;
      tmenu.lsel = tmenu.lscr = 0;
    }
    break;
  }
}

static void keypress_popup_text(unsigned newkeys) {
  // Physical key for page up/down/left/right, per turn
  static const uint16_t dirs[4][4] = {
    { KEY_BUTTUP,    KEY_BUTTDOWN,  KEY_BUTTLEFT,  KEY_BUTTRIGHT },
    { KEY_BUTTRIGHT, KEY_BUTTLEFT,  KEY_BUTTUP,    KEY_BUTTDOWN  },
    { KEY_BUTTDOWN,  KEY_BUTTUP,    KEY_BUTTRIGHT, KEY_BUTTLEFT  },
    { KEY_BUTTLEFT,  KEY_BUTTRIGHT, KEY_BUTTDOWN,  KEY_BUTTUP    },
  };
  const uint16_t *d = dirs[txt_rot];
  const bool up = newkeys & d[0], down = newkeys & d[1], left = newkeys & d[2], right = newkeys & d[3];
  txt_autot = frame_count;          // (any key restarts the auto page turn wait)

  if (tmenu.open) {
    keypress_txt_menu(up, down, left, right, newkeys);
    return;
  }
  if (newkeys & KEY_BUTTSTA) {
    txt_open_menu();
    return;
  }
  if (newkeys & KEY_BUTTSEL) {
    txt_rot = (txt_rot + 1) & 3;       // A quarter turn clockwise
    return;
  }
  const bool pgup = left || (newkeys & KEY_BUTTL), pgdn = right || (newkeys & KEY_BUTTR);
  if (!(up || down || pgup || pgdn))
    return;

  char tmp[TXT_LINE_MAX];
  const unsigned tw = txt_tw();
  txt_mem(true);
  if (down) {
    if (txt.next < txt.len)
      txt.top = txt_line(&txt_src, txt.top, tw, tmp);
  }
  else if (up) {
    if (txt.top > txt.start)
      txt.top = MAX(txt.start, txt_prev_line(&txt_src, txt.top, tw));
  }
  else if (pgdn) {
    if (txt.next < txt.len)
      txt.top = txt.next;
  }
  else {
    for (unsigned i = 0; i < txt_rows() && txt.top > txt.start; i++)
      txt.top = MAX(txt.start, txt_prev_line(&txt_src, txt.top, tw));
  }
  txt_mem(false);
}

static void menu_keypress_inner(unsigned newkeys) {
  if (spop.alert_msg) {
    // Modal message pop up!
    if (newkeys & (KEY_BUTTA | KEY_BUTTB))
      spop.alert_msg = NULL;
  }
  else if (spop.qpop.message) {
    // Modal confirm/question dialog
    if (newkeys & (KEY_BUTTUP | KEY_BUTTDOWN))
      spop.qpop.option ^= 1;
    else if (newkeys & KEY_BUTTB)
      spop.qpop.message = NULL;   // Exit the modal dialog.
    else if (newkeys & KEY_BUTTA) {
      if (spop.qpop.callback) {
        if (spop.qpop.option && spop.qpop.clear_popup_ok)
          spop.pop_num = POPUP_NONE;
        spop.qpop.callback(spop.qpop.option);
      }
      spop.qpop.message = NULL;   // Exit the modal dialog.
    }
  }
  else if (spop.rtcpop.callback) {
    if (newkeys & KEY_BUTTLEFT)
      spop.rtcpop.selector = MAX(0, spop.rtcpop.selector - 1);
    if (newkeys & KEY_BUTTRIGHT)
      spop.rtcpop.selector = MIN(4, spop.rtcpop.selector + 1);

    if (newkeys & KEY_BUTTUP)
      ((uint8_t*)&spop.rtcpop.val)[spop.rtcpop.selector]++;
    if (newkeys & KEY_BUTTDOWN)
      ((uint8_t*)&spop.rtcpop.val)[spop.rtcpop.selector]--;

    if (newkeys & (KEY_BUTTUP|KEY_BUTTDOWN))
      fixdate(&spop.rtcpop.val);

    if (newkeys & KEY_BUTTB) {
      spop.rtcpop.selector = 0;
      spop.rtcpop.callback = NULL;
    }
    else if (newkeys & KEY_BUTTA) {
      spop.rtcpop.selector = 0;
      spop.rtcpop.callback();
      spop.rtcpop.callback = NULL;
    }
  }
  else if (spop.pop_num) {
    const int subcnt = popup_windows[spop.pop_num - 1].max_submenu;
    // L/R switch sub-pages, but only in pop-ups that actually have sub-pages
    // (the START menu and the settings window do not use them).
    if (subcnt > 1 && (newkeys & KEY_BUTTL)) {
      spop.submenu = (spop.submenu + subcnt - 1) % subcnt;
      pane_dir = -1;
    }
    if (subcnt > 1 && (newkeys & KEY_BUTTR)) {
      spop.submenu = (spop.submenu + 1) % subcnt;
      pane_dir = 1;
    }

    // Close pop-up on B button (the text reader menu handles it itself).
    if ((newkeys & KEY_BUTTB) && !(spop.pop_num == POPUP_TEXT && tmenu.open)) {
      if (spop.pop_num == POPUP_TEXT)
        text_close();       // (remembers the reading position)
      if (spop.pop_num == POPUP_IMAGE)
        image_close();
      spop.pop_num = POPUP_NONE;
    }
    else {
      const t_mkeyupd_fn keyfns[] = {
        NULL,
        keypress_popup_loadgba,
        keypress_popup_savefile,
        keypress_popup_flash,
        keypress_popup_filemgr,
        #ifdef SUPPORT_NORGAMES
        keypress_popup_norwrite,
        keypress_popup_norload,
        #endif
        keypress_popup_text,
        keypress_popup_image,
        keypress_popup_system,
      };
      keyfns[spop.pop_num](newkeys);
    }
  } else {
    // L/R cycles through the game tabs, START opens the system menu.
    if (newkeys & (KEY_BUTTL | KEY_BUTTR)) {
      unsigned cur = 0;
      for (unsigned i = 0; i < game_tab_cnt; i++)
        if (game_tabs[i] == smenu.menu_tab)
          cur = i;
      cur = (newkeys & KEY_BUTTL) ? (cur + game_tab_cnt - 1) % game_tab_cnt
                                  : (cur + 1) % game_tab_cnt;
      smenu.menu_tab = game_tabs[cur];
    }
    if (newkeys & KEY_BUTTSTA) {
      spop.pop_num = POPUP_SYSTEM;       // Opens in the last tab used
      spop.anim = 0;
      smenu.anim_state = 0;
    }

    if (newkeys & (KEY_BUTTL | KEY_BUTTR | KEY_BUTTUP | KEY_BUTTDOWN))
      smenu.anim_state = 0;
    if ((newkeys & KEY_BUTTA) && !spop.pop_num) {
      // Show the flash right away: what A starts (reading the file, opening a folder) blocks the
      // menu for a while, so a flash that waited for the next frame would never be seen.
      if (ui_anim && menu_ready) {
        press_flash = 7;
        menu_render(1);
        menu_flip();
        const unsigned f0 = frame_count;
        while (frame_count - f0 < 4);
        press_flash = 0;
      }
    }

    const t_mkeyupd_fn keyfns[] = {
      keypress_menu_recent,
      keypress_menu_browse,
      #ifdef SUPPORT_NORGAMES
      keypress_menu_norbrowse,
      #endif
    };
    // Do not handle the key that just opened a pop-up in the page below.
    if (!spop.pop_num)
      keyfns[smenu.menu_tab](newkeys);
  }
}

void menu_keypress(unsigned newkeys) {
  menu_keypress_inner(newkeys);

  // Navigation sounds (the keys are handled first so a changed sound setting applies right away)
  if (!ui_sound) {
    if (snd_on)
      ui_sound_stop();
    return;
  }
  if (newkeys & KEY_BUTTA)
    ui_beep(UiSndOk);
  else if (newkeys & KEY_BUTTB)
    ui_beep(UiSndBack);
  else if (newkeys & (KEY_BUTTL | KEY_BUTTR | KEY_BUTTSTA))
    ui_beep(UiSndTab);
  else if (newkeys & (KEY_BUTTUP | KEY_BUTTDOWN | KEY_BUTTLEFT | KEY_BUTTRIGHT))
    ui_beep(UiSndMove);
}

// Only the D-pad repeats (a held A must not launch several games, or B climb several folders)
const uint16_t keyrep = 0x0F0;
static uint32_t keyreptmr[10] = {0};
static uint8_t  keyrepcnt[10] = {0};
static uint32_t prev_keys = 0;

// Handle button input. Supports key re-press whenever a button is held for a while.
// This key repeat pattern can be tuned for speed and what not.
uint16_t get_keypress() {
  uint32_t ckeys = curr_pressed_keys();
  uint32_t edges = take_key_edges();      // Presses that happened while we were busy
  uint32_t mkeys = 0;
  for (unsigned i = 0; i < 10; i++) {
    if ((edges & (1 << i)) && !((ckeys | prev_keys) & (1 << i))) {
      // A tap that was over before we polled (we were busy): the V-blank sampling saw it.
      keyreptmr[i] = systime() + KEY_REPEAT_INITIAL;
      mkeys |= (1 << i);
      keyrepcnt[i] = 0;
    }
    else if (ckeys & (1 << i)) {
      if (!(prev_keys & (1 << i))) {
        keyreptmr[i] = systime() + KEY_REPEAT_INITIAL;
        mkeys |= (1 << i);
        keyrepcnt[i] = 0;
      }
      else if (((1 << i) & keyrep) && systime() > keyreptmr[i]) {
        if (keyrepcnt[i] > KEY_REPEAT_CNT1)
          keyreptmr[i] = systime() + KEY_REPEAT_FAST;
        else {
          keyreptmr[i] = systime() + KEY_REPEAT_MID;
          keyrepcnt[i]++;
        }
        mkeys |= (1 << i);
      }
    }
    else
      keyreptmr[i] = 0;
  }

  prev_keys = ckeys;
  return mkeys;
}

