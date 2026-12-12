/*
 * Text reader helpers shared by the firmware menu and the in-game menu.
 */

#include <string.h>

#include "common.h"
#include "txtview.h"
#include "utf_util.h"
#include "fonts/font_render.h"
#include "fatfs/ff.h"

#define TXTPOS_FILE      "/.superfw/txtpos.bin"
#define TXTPOS_COUNT     64
#define IMGPOS_FILE      "/.superfw/imgpos.bin"

// Length of the UTF-8 sequence starting at off, 0 if it is not valid (or it is cut by the end).
static unsigned seq_len(const t_txtsrc *s, unsigned off, int c) {
  const unsigned l = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
  if (!l || (l == 2 && c < 0xC2) || off + l > s->len)
    return 0;
  for (unsigned k = 1; k < l; k++)
    if ((s->getb(off + k) & 0xC0) != 0x80)
      return 0;
  return l;
}

static inline bool is_word(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         c == '\'' || c == '-' || c == '_';
}

unsigned txt_line(const t_txtsrc *s, unsigned off, unsigned maxw, char *out) {
  uint8_t map[TXT_LINE_MAX];      // Source offset (from off) of each output byte
  unsigned n = 0, p = off;

  // Copy the rest of the paragraph (as much as fits in the buffer): no carriage returns, tabs as
  // spaces and a '?' for any byte that is not valid UTF-8.
  while (p < s->len && n + 4 < TXT_LINE_MAX && p - off < 250) {
    int c = s->getb(p);
    if (c == '\n')
      break;
    if (c == '\r' || c == 0) {
      p++;
      continue;
    }
    const unsigned l = seq_len(s, p, c);
    if (!l) {
      map[n] = p - off;
      out[n++] = '?';
      p++;
      continue;
    }
    for (unsigned k = 0; k < l; k++) {
      map[n] = p - off;
      out[n++] = k ? s->getb(p + k) : (c == '\t' ? ' ' : c);
    }
    p += l;
  }
  out[n] = 0;

  unsigned fit = font_width_cap(out, maxw);
  if (fit >= n) {
    // The rest of the paragraph fits: the next line starts after the line break
    if (p < s->len && s->getb(p) == '\n')
      p++;
    return p;
  }
  if (!fit) {
    fit = utf8_chlen(out);          // (a character wider than the line: it goes alone)
    if (fit > n)
      fit = n;
  }
  // Do not split words of latin text: break at the last space instead (if there is one)
  if (is_word(out[fit]) && is_word(out[fit - 1])) {
    unsigned k = fit;
    while (k > 0 && out[k - 1] != ' ')
      k--;
    if (k > 0)
      fit = k;
  }
  unsigned next = off + map[fit];
  // A wrapped line does not start with the space it was broken at
  if (out[fit] == ' ')
    next++;
  out[fit] = 0;
  return next;
}

unsigned txt_para_start(const t_txtsrc *s, unsigned off, unsigned limit) {
  const unsigned stop = off > limit ? off - limit : 0;
  unsigned p = off;
  while (p > stop && s->getb(p - 1) != '\n')
    p--;
  // (stopped by the limit: do not start in the middle of a character)
  while (p < off && (s->getb(p) & 0xC0) == 0x80)
    p++;
  return p;
}

unsigned txt_prev_line(const t_txtsrc *s, unsigned off, unsigned maxw) {
  if (!off)
    return 0;
  // Lay out the paragraph before off from its start, the last line that starts before off is it
  char tmp[TXT_LINE_MAX];
  unsigned p = txt_para_start(s, off - 1, 4096), prev = p;
  while (p < off) {
    prev = p;
    const unsigned q = txt_line(s, p, maxw, tmp);
    if (q <= p)
      break;
    p = q;
  }
  return prev;
}

unsigned txt_percent(unsigned pos, unsigned span) {
  if (!span)
    return 0;
  return span < 40000000u ? pos * 100 / span : pos / (span / 100);
}

bool txt_is_utf8(const uint8_t *b, unsigned len) {
  unsigned i = 0;
  while (i < len) {
    const uint8_t c = b[i];
    const unsigned l = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 && c >= 0xC2 ? 2 : (c & 0xF0) == 0xE0 ? 3 :
                       (c & 0xF8) == 0xF0 && c <= 0xF4 ? 4 : 0;
    if (!l)
      return false;
    for (unsigned k = 1; k < l; k++) {
      if (i + k >= len)
        return true;           // Cut by the end of the buffer
      if ((b[i + k] & 0xC0) != 0x80)
        return false;
    }
    i += l;
  }
  return true;
}

// FNV-1a of the path, identifies the file in the positions table.
uint32_t txt_path_hash(const char *s) {
  uint32_t h = 2166136261u;
  while (*s)
    h = (h ^ (uint8_t)*s++) * 16777619u;
  return h ? h : 1;
}

// Small state files (positions, settings, bookmarks) are never truncated in place: the new contents
// go to "<file>.tmp", then replace the file. A power off in the middle leaves either the old file or
// the complete new one (as the .tmp, which the readers fall back to).
#define TMP_SUFFIX       ".tmp"

static void tmp_name(char *out, const char *path) {
  strcpy(out, path);
  strcat(out, TMP_SUFFIX);
}

bool txt_file_open(FIL *fd, const char *path) {
  char tmp[64];
  if (FR_OK == f_open(fd, path, FA_READ))
    return true;
  if (strlen(path) + sizeof(TMP_SUFFIX) > sizeof(tmp))
    return false;
  tmp_name(tmp, path);
  return FR_OK == f_open(fd, tmp, FA_READ);
}

bool txt_file_save(const char *path, const void *data, unsigned len) {
  char tmp[64];
  if (strlen(path) + sizeof(TMP_SUFFIX) > sizeof(tmp))
    return false;
  tmp_name(tmp, path);
  // (a .tmp left by a power off between the unlink and the rename is the only copy: keep it)
  f_rename(tmp, path);

  FIL fd;
  if (FR_OK != f_open(&fd, tmp, FA_WRITE | FA_CREATE_ALWAYS))
    return false;
  UINT wr = 0;
  const bool ok = FR_OK == f_write(&fd, data, len, &wr) && wr == len;
  if (FR_OK != f_close(&fd) || !ok) {
    f_unlink(tmp);
    return false;
  }
  f_unlink(path);
  return FR_OK == f_rename(tmp, path);
}

typedef struct {
  uint32_t hash, off;
} t_txtpos;

static unsigned pos_read(const char *file, t_txtpos *tbl) {
  FIL fd;
  UINT rd = 0;
  if (!txt_file_open(&fd, file))
    return 0;
  if (FR_OK != f_read(&fd, tbl, TXTPOS_COUNT * sizeof(t_txtpos), &rd))
    rd = 0;
  f_close(&fd);
  return rd / sizeof(t_txtpos);
}

static bool pos_find(const char *file, uint32_t h, uint32_t *off) {
  t_txtpos tbl[TXTPOS_COUNT];
  const unsigned n = pos_read(file, tbl);
  for (unsigned i = 0; i < n; i++)
    if (tbl[i].hash == h) {
      *off = tbl[i].off;
      return true;
    }
  return false;
}

static void pos_save(const char *file, const char *path, uint32_t off) {
  t_txtpos tbl[TXTPOS_COUNT + 1];
  const unsigned n = pos_read(file, &tbl[1]);
  const uint32_t h = txt_path_hash(path);
  // This file first, then the others (without the old entry of this file)
  unsigned cnt = 1;
  tbl[0].hash = h;
  tbl[0].off = off;
  for (unsigned i = 1; i <= n && cnt < TXTPOS_COUNT; i++)
    if (tbl[i].hash != h)
      tbl[cnt++] = tbl[i];
  txt_file_save(file, tbl, cnt * sizeof(t_txtpos));
}

uint32_t txt_pos_load(const char *path) {
  uint32_t off = 0;
  pos_find(TXTPOS_FILE, txt_path_hash(path), &off);
  return off;
}

void txt_pos_save(const char *path, uint32_t off) {
  pos_save(TXTPOS_FILE, path, off);
}

// The picture guides keep their own table (they used to share the text one, and pushed books out
// of it): look there first, then in the text table for places saved by older versions.
uint32_t img_pos_load(const char *dir) {
  const uint32_t h = txt_path_hash(dir);
  uint32_t off = 0;
  if (!pos_find(IMGPOS_FILE, h, &off))
    pos_find(TXTPOS_FILE, h, &off);
  return off;
}

void img_pos_save(const char *dir, uint32_t idx) {
  pos_save(IMGPOS_FILE, dir, idx);
}

#define TXTCFG_FILE      "/.superfw/txtcfg.bin"

// Reader settings (packed by the caller), kept across power off. Returns 0xFFFFFFFF if none.
uint32_t txt_cfg_load(void) {
  FIL fd;
  UINT rd = 0;
  uint32_t v = 0xFFFFFFFF;
  if (!txt_file_open(&fd, TXTCFG_FILE))
    return v;
  if (FR_OK != f_read(&fd, &v, sizeof(v), &rd) || rd != sizeof(v))
    v = 0xFFFFFFFF;
  f_close(&fd);
  return v;
}

void txt_cfg_save(uint32_t v) {
  txt_file_save(TXTCFG_FILE, &v, sizeof(v));
}

// Play time per game: a table of (key, seconds) records. It is read a few records at a time (the
// in-game menu runs on a small stack) and updated in place, one record per write: the file is
// never truncated, so a power off can at worst lose the record being written.
#define PLAYTIME_FILE    "/.superfw/playtime.bin"
#define PLAYTIME_RECS    512
#define PLAYTIME_CHUNK   32

typedef struct {
  uint32_t key, secs;
} t_playtime;

uint32_t playtime_key(const char *path) {
  char tmp[256];
  unsigned n = 0, dot = 0;
  for (; path[n] && n < sizeof(tmp) - 1; n++) {
    tmp[n] = path[n];
    if (path[n] == '.')
      dot = n;
    else if (path[n] == '/')
      dot = 0;
  }
  tmp[dot ? dot : n] = 0;
  return txt_path_hash(tmp);
}

// Looks for key in the open file. Returns its record number (or -1) and its seconds, the number of
// records and the record with the least play time (the one that goes when the table is full).
static int playtime_find(FIL *fd, uint32_t key, uint32_t *secs, unsigned *nrec, unsigned *least) {
  t_playtime buf[PLAYTIME_CHUNK];
  unsigned n = 0, lidx = 0;
  uint32_t lsecs = ~0U;
  int found = -1;
  while (n < PLAYTIME_RECS) {
    UINT rd = 0;
    if (FR_OK != f_read(fd, buf, sizeof(buf), &rd) || rd < sizeof(t_playtime))
      break;
    const unsigned cnt = MIN(rd / sizeof(t_playtime), PLAYTIME_RECS - n);
    for (unsigned i = 0; i < cnt; i++, n++) {
      if (found < 0 && buf[i].key == key) {
        found = n;
        *secs = buf[i].secs;
      }
      if (buf[i].secs < lsecs) {
        lsecs = buf[i].secs;
        lidx = n;
      }
    }
    if (rd < sizeof(buf))
      break;
  }
  *nrec = n;
  *least = lidx;
  return found;
}

uint32_t playtime_get(uint32_t key) {
  FIL fd;
  if (FR_OK != f_open(&fd, PLAYTIME_FILE, FA_READ))
    return 0;
  uint32_t secs = 0;
  unsigned n, least;
  if (playtime_find(&fd, key, &secs, &n, &least) < 0)
    secs = 0;
  f_close(&fd);
  return secs;
}

uint32_t playtime_add(uint32_t key, uint32_t secs) {
  FIL fd;
  if (!secs)
    return playtime_get(key);
  if (FR_OK != f_open(&fd, PLAYTIME_FILE, FA_READ | FA_WRITE | FA_OPEN_ALWAYS))
    return secs;
  t_playtime rec = { key, 0 };
  unsigned n, least;
  int idx = playtime_find(&fd, key, &rec.secs, &n, &least);
  if (idx < 0)
    idx = n < PLAYTIME_RECS ? n : least;      // New game: at the end, or over the least played one
  rec.secs += secs;
  UINT wr;
  if (FR_OK == f_lseek(&fd, idx * sizeof(t_playtime)))
    f_write(&fd, &rec, sizeof(rec), &wr);
  f_close(&fd);
  return rec.secs;
}
