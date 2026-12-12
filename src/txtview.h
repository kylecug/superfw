/*
 * Text reader helpers shared by the firmware menu and the in-game menu: line layout of UTF-8
 * text (wrapped to a pixel width with the current font) and the saved reading positions.
 */

#ifndef _TXTVIEW_H_
#define _TXTVIEW_H_

#include <stdint.h>
#include <stdbool.h>

#include "fatfs/ff.h"

// The text being read: its bytes are read through a callback (the text can live in SDRAM or be
// read from the SD card a chunk at a time).
typedef struct {
  int (*getb)(unsigned off);   // Byte at off (0 <= off < len)
  unsigned len;
} t_txtsrc;

#define TXT_LINE_MAX     128   // Bytes of a display line, including the terminator

// Lays out the display line that starts at off: writes it (NUL terminated, valid UTF-8, without
// the line break) to out[TXT_LINE_MAX] and returns where the next line starts.
unsigned txt_line(const t_txtsrc *s, unsigned off, unsigned maxw, char *out);

// Start of the display line before the one that starts at off.
unsigned txt_prev_line(const t_txtsrc *s, unsigned off, unsigned maxw);

// Start of the paragraph (the byte after the previous line break) that contains off, looking
// back at most limit bytes.
unsigned txt_para_start(const t_txtsrc *s, unsigned off, unsigned limit);

// pos as a percentage of span (32 bit math only: no 64 bit division helpers in the in-game menu).
unsigned txt_percent(unsigned pos, unsigned span);

// Whether a buffer looks like UTF-8 (a sequence cut at the end of the buffer is fine).
bool txt_is_utf8(const uint8_t *buf, unsigned len);

// Identifies a file (FNV-1a of its path, never 0).
uint32_t txt_path_hash(const char *path);

// Small state files: saved to "<path>.tmp" first, then put in place of the file, so a power off
// never leaves a truncated file. txt_file_open opens the file (or the .tmp if the power went off
// between the two steps) for reading.
bool txt_file_save(const char *path, const void *data, unsigned len);
bool txt_file_open(FIL *fd, const char *path);

// Reading positions, kept per file in /.superfw/txtpos.bin (most recent first).
uint32_t txt_pos_load(const char *path);
void txt_pos_save(const char *path, uint32_t off);

// Picture shown last in each picture guide (folder), /.superfw/imgpos.bin.
uint32_t img_pos_load(const char *dir);
void img_pos_save(const char *dir, uint32_t idx);

// Reader settings, /.superfw/txtcfg.bin (0xFFFFFFFF from load: nothing saved yet).
uint32_t txt_cfg_load(void);
void txt_cfg_save(uint32_t v);

// Play time per game, kept in /.superfw/playtime.bin (updated in place, one record at a time; when
// all 512 records are in use a new game takes the place of the least played one). The key is the ROM path without its extension
// (the in-game menu knows the path of the .txt guide next to the ROM, same name).
uint32_t playtime_key(const char *path);
uint32_t playtime_get(uint32_t key);
uint32_t playtime_add(uint32_t key, uint32_t secs);     // Returns the new total

#endif
