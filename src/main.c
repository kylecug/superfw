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

#include "gbahw.h"
#include "settings.h"
#include "save.h"
#include "patchengine.h"
#include "supercard_driver.h"
#include "nanoprintf.h"
#include "fonts/font_render.h"
#include "common.h"
#include "fatfs/ff.h"
#include "flash.h"

// Global variables
FATFS sdfs;          // FatFS mounted filesystem
bool isgba = true;   // Has some alternative paths for NDS.
bool fastew = false; // EWRAM can be overclocked (from the look of it at least).
bool slowsd = true;  // Whether we use slow SD mirrors for SD operations.

t_flash_info flashinfo;
t_card_info sd_info;
t_patchdb_info pdbinfo;

void *font_base_addr = (void*)ROM_FONTBASE_U8;

static void wait_for_vblank() {
  while (!(REG_DISPSTAT & DISPSTAT_VBLANK));
}

void setup_video() {
  // Stop screen, clear VRAM and palette RAM.
  REG_DISPCNT = 0x80;
  dma_memset16(MEM_VRAM, 0xffff, MEM_VRAM_SIZE / 2);
  dma_memset16(MEM_PALETTE, 0xffff, MEM_PALETTE_SIZE / 2);
  MEM_PALETTE[0] = 0x0;

  // Setup BG mode 4, with single buffering, enable display now!
  wait_for_vblank();
  REG_DISPCNT = 0x4 | 0x1400 | 0x40;
}

#define display_info_msg_fmt(msg, ...) {   \
  unsigned off = (isgba ? (SCREEN_HEIGHT - 32) * SCREEN_WIDTH + 16 : \
                          (NDS_SCREEN_HEIGHT - 32) * NDS_SCREEN_WIDTH + 16); \
  uint8_t *basept = (uint8_t*)&MEM_VRAM_U8[off]; \
  char buf[40];                       \
  npf_snprintf(buf, sizeof(buf), msg, __VA_ARGS__); \
  draw_text_idx8_bus16(buf, basept, isgba ? SCREEN_WIDTH : NDS_SCREEN_WIDTH, 0x5); \
}

#define display_info_msg(msg) {   \
  unsigned off = (isgba ? (SCREEN_HEIGHT - 32) * SCREEN_WIDTH + 16 : \
                          (NDS_SCREEN_HEIGHT - 32) * NDS_SCREEN_WIDTH + 16); \
  uint8_t *basept = (uint8_t*)&MEM_VRAM_U8[off]; \
  draw_text_idx8_bus16(msg, basept, isgba ? SCREEN_WIDTH : NDS_SCREEN_WIDTH, 0x5); \
}

#define display_info_clear() {   \
  unsigned off = (isgba ? (SCREEN_HEIGHT - 32) * SCREEN_WIDTH + 16 : \
                          (NDS_SCREEN_HEIGHT - 32) * NDS_SCREEN_WIDTH + 16); \
  uint8_t *basept = (uint8_t*)&MEM_VRAM_U8[off]; \
  dma_memset16(basept, 0x0000, 8 * (isgba ? SCREEN_WIDTH : NDS_SCREEN_WIDTH)); \
}

#define fatal_init_error(msg, ...) {    \
  display_info_msg_fmt(msg, __VA_ARGS__);   \
  while(1);    /* Hang in here, not much to do! */ \
}

void init_sdcard_and_mount() {
  // Init the SD card hardware
  unsigned ret = sdcard_init(&sd_info);
  if (ret)
    fatal_init_error("Fatal SD card init err: %d", ret);

  // Attempt to mount the FAT/exFAT filesystem, see if it is valid!
  ret = f_mount(&sdfs, "0:", 1);
  if (ret)
    fatal_init_error("Cannot mount FATfs: %d", ret);
}

void check_pending_saves() {
  // Check if there's a pending save in the SRAM, and dump it.
  // TODO: add some key combo to skip this?
  if (FR_OK == f_stat(PENDING_SAVE_FILEPATH, NULL)) {
    display_info_msg("Writing previous savegame ...");

    unsigned ecode = flush_pending_sram();
    if (ecode == ERR_SAVE_FLUSH_WRITEFAIL) {
      // Display error messages briefly if any
      display_info_clear();
      display_info_msg("Failed to write savegame to SD!");
      wait_ms(4000);
    }

    // Delete the sentinel file unconditionally.
    f_unlink(PENDING_SAVE_FILEPATH);
  }
}

volatile unsigned frame_count = 0;

// Key presses seen at V-blank time: a press is remembered even if the menu is busy (rendering,
// reading the SD card) and polls the keys too late to see it held.
static volatile uint16_t key_edges = 0;
static uint16_t key_irq_prev = 0;
static volatile unsigned key_edge_frame[10];
#define KEY_EDGE_MAX_AGE   12    // Frames: older presses are dropped (they happened during some long operation)

void irq_handler_fn() {
  // Clear all IRQs just in case
  REG_IF = 0xFFFF;
  // Gets called on every V-blank IRQ.
  frame_count++;

  const uint16_t keys = (REG_KEYINPUT ^ 0x3FF) & 0x3FF;
  const uint16_t pressed = keys & ~key_irq_prev;
  key_irq_prev = keys;
  for (unsigned i = 0; i < 10; i++)
    if (pressed & (1 << i))
      key_edge_frame[i] = frame_count;
  key_edges |= pressed;
}

// Returns (and forgets) the keys pressed since the last call.
uint16_t take_key_edges(void) {
  set_irq_enable(false);
  const uint16_t edges = key_edges;
  key_edges = 0;
  set_irq_enable(true);

  uint16_t ret = 0;
  for (unsigned i = 0; i < 10; i++)
    if ((edges & (1 << i)) && frame_count - key_edge_frame[i] <= KEY_EDGE_MAX_AGE)
      ret |= 1 << i;
  return ret;
}

// Sleeps until the next interrupt (V-blank), the CPU does nothing while the menu is idle.
static inline void cpu_halt(void) {
  __asm__ volatile("swi 2" ::: "memory", "r0", "r1", "r2", "r3");
}

uint32_t systime() {
  return (frame_count * 50) / 3;
}

// Holding R while the SuperFW firmware starts (that is, when its page shows up, no matter whether
// the console was powered on or the cart was launched from a DS) makes it ignore the settings
// stored in the SD card and use the defaults. Handy if a setting prevents the menu from working.
static inline bool defaults_key_held() {
  return ((~REG_KEYINPUT) & KEY_BUTTR) != 0;
}

// Firmware version right below the boot logo (drawn by rom_boot.S in the middle of the screen).
static void display_version(void) {
  char buf[48];
  npf_snprintf(buf, sizeof(buf), "Version %lu.%lu " CUSTOM_NAME " v%u",
               (unsigned long)(VERSION_WORD >> 16), (unsigned long)(VERSION_WORD & 0xFFFF), (unsigned)CUSTOM_VERSION);
  const unsigned x = ((SCREEN_WIDTH - font_width(buf)) / 2) & ~1U;
  const unsigned y = SCREEN_HEIGHT / 2 + 18;
  draw_text_idx8_bus16(buf, (uint8_t*)&MEM_VRAM_U8[y * SCREEN_WIDTH + x], SCREEN_WIDTH, 0x5);
}

static int main_gba() {
  bool use_defaults = defaults_key_held();
  display_version();

  // Setup (if enabled) the SIO in UART mode so we can log stuff.
  #ifdef ENABLE_UART_LOGGING
    REG_RCNT   = 0x0000;
    REG_SIOCNT = 0x0000;
    REG_SIOCNT = 0x3583;  // UART MODE (115200bps)
  #endif

  // Setup WAITCNT for faster SD-card access.
  REG_WAITCNT = 0x40c0;    // 0x8-0x9: Use 4/2 waitstates (default, slow for SDRAM)
                           // 0xA-0xB: Use 2/1 for fast SD interface access

  // Video is configured in Mode 4 with the logo rendered on the screen.

  // Setup the ROM mapping to allow SD driver. Allow SDRAM usage (as buffer)
  set_supercard_mode(MAPPED_SDRAM, true, true);

  // This hangs on failure since it is fatal.
  init_sdcard_and_mount();
  use_defaults |= defaults_key_held();

  // Check if we need to save SRAM before doing anything else.
  check_pending_saves();

  // Check if there's a pending SRAM test and perform it.
  int sram_tres = check_peding_sram_test();

  // Load settings files (unless R is held, sample it once more since SD init takes a while)
  use_defaults |= defaults_key_held();
  if (use_defaults) {
    display_info_msg("R held: using default settings");
  } else {
    load_settings();
  }

  // Load patchdb info.
  set_supercard_mode(MAPPED_SDRAM, true, false);
  memset(&pdbinfo, 0, sizeof(pdbinfo));
  patchmem_dbinfo((uint8_t*)ROM_PATCHDB_U8, &pdbinfo.patch_count, pdbinfo.version, pdbinfo.date, pdbinfo.creator);
  set_supercard_mode(MAPPED_SDRAM, true, true);

  // Configure video mode so we can render the menu.
  setup_video();

  // Setup the IRQ handler, we track V-Blank interrupt (to count frames)
  REG_DISPSTAT |= DISPSTAT_VBLANK_IRQ;
  REG_IRQ_HANDLER_ADDR = (uintptr_t)&gba_irq_handler;
  REG_IF = 0xFFFF;
  REG_IE = 0x0001;
  REG_IME = 1;
  set_irq_enable(true);

  // Initialize menu, start displaying some UI to the user.
  menu_init(sram_tres);

  menu_render(1);
  menu_flip();

  // Frames are only drawn when something changes: after key presses and while animations run.
  // An idle menu costs nothing (and the screen simply keeps showing the last frame).
  bool redraw = false;
  unsigned prev_frame = frame_count;
  while (1) {
    uint16_t mkeys = get_keypress();
    if (mkeys) {
      menu_keypress(mkeys);
      redraw = true;
    }

    if (menu_background())
      redraw = true;

    const unsigned cframe = frame_count;
    if (redraw || !menu_is_idle()) {
      // Animations advance once per video frame, wait for the next one if it hasn't started yet.
      if (!redraw && cframe == prev_frame) {
        cpu_halt();
        continue;
      }

      #ifdef EMU_SD
      const unsigned t0f = frame_count, t0v = REG_VCOUNT;
      #endif
      menu_render(cframe != prev_frame ? cframe - prev_frame : 1);
      redraw = false;
      #ifdef EMU_SD
      {   // Test builds report how many scanlines the render took (228 per frame) to the emulator
        volatile uint32_t *dbg = (volatile uint32_t*)0x09F00040;
        // frame_count ticks at V-blank (line 160), so count lines from there.
        const unsigned v1 = REG_VCOUNT, f1 = frame_count;
        const int lines = (int)(f1 - t0f) * 228 + (int)((v1 + 68) % 228) - (int)((t0v + 68) % 228);
        dbg[0] = lines;
        dbg[1]++;
        dbg[2] += lines;
      }
      #endif

      wait_for_vblank();    // Avoid tearing.
      menu_flip();
    } else {
      cpu_halt();           // Nothing to draw: wait for the next V-blank (keys are read once per frame)
    }
    prev_frame = cframe;
  }

  return 0;
}

static int main_nds() {
  // Video is already ON and inited along with some basic initialization.

  // Mount SD card.
  set_supercard_mode(MAPPED_SDRAM, true, true);
  init_sdcard_and_mount();

  // Check if we need to save SRAM before doing anything else.
  check_pending_saves();

  // Proceed to load BOOT.NDS from disk, if exists
  unsigned errc = load_nds("/BOOT.NDS", (void*)dldi_payload);

  if (errc)
    fatal_init_error("Cannot load BOOT.NDS: %d", errc);

  // Proceed with ARM7 sync and reset to homebrew.
  nds_launch();

  // Should never reach here :D
  while (1);

  return 0;
}

int main() {
  // Detect whether we are running on GBA or NDS.
  isgba = !running_on_nds();
  // Similarly detect if EWRAM seems overclockable (GBA but not micro).
  fastew = test_fast_ewram();

  // Take a look at what flash we have.
  flash_identify(&flashinfo);

  if (isgba)
    return main_gba();
  else
    return main_nds();
}

