/*
 * Host tests for txtview.c: line layout, UTF-8 checks, the reading positions / settings files and
 * the play time table (FatFs is replaced by fatfs_stub.c, files go to a temporary folder).
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "txtview.h"

void fatfs_stub_root(const char *r);

// Font stub: every character is 1 pixel wide
unsigned font_width_cap(const char *s, unsigned max_width) {
  unsigned n = 0, w = 0;
  while (s[n] && w < max_width) {
    unsigned l = 1;
    while ((s[n + l] & 0xC0) == 0x80)
      l++;
    n += l;
    w++;
  }
  return n;
}

static const char *text;
static int getb(unsigned off) { return (uint8_t)text[off]; }

static t_txtsrc src(const char *t) {
  text = t;
  t_txtsrc s = { getb, strlen(t) };
  return s;
}

static void test_lines(void) {
  char out[TXT_LINE_MAX];
  t_txtsrc s = src("hello world foo\r\nbar");
  unsigned p = txt_line(&s, 0, 8, out);
  assert(!strcmp(out, "hello ") && p == 6);        // broken after the space
  p = txt_line(&s, p, 20, out);
  assert(!strcmp(out, "world foo") && p == 17);    // CR dropped, LF skipped
  p = txt_line(&s, p, 20, out);
  assert(!strcmp(out, "bar") && p == s.len);

  // No spaces (CJK): broken at the width; a word longer than a line is cut
  s = src("\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89\xe5\x9b\x9b");    // 一二三四
  p = txt_line(&s, 0, 3, out);
  assert(!strcmp(out, "\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89") && p == 9);
  s = src("abcdefghij");
  p = txt_line(&s, 0, 4, out);
  assert(!strcmp(out, "abcd") && p == 4);

  // Bytes that are not UTF-8 become '?', tabs become spaces
  s = src("a\xff\tb");
  txt_line(&s, 0, 20, out);
  assert(!strcmp(out, "a? b"));

  // txt_prev_line walks back over what txt_line laid out
  s = src("one two three four five six\nseven");
  unsigned starts[16], n = 0;
  for (p = 0; p < s.len; ) {
    starts[n++] = p;
    p = txt_line(&s, p, 9, out);
  }
  for (unsigned i = n - 1; i > 0; i--)
    assert(txt_prev_line(&s, starts[i], 9) == starts[i - 1]);
  assert(txt_prev_line(&s, 0, 9) == 0);
}

static void test_utf8(void) {
  assert(txt_is_utf8((const uint8_t*)"plain", 5));
  assert(txt_is_utf8((const uint8_t*)"\xe4\xb8\x80", 3));
  assert(txt_is_utf8((const uint8_t*)"\xe4\xb8", 2));          // cut by the end: fine
  assert(!txt_is_utf8((const uint8_t*)"\xc0\x80", 2));         // overlong
  assert(!txt_is_utf8((const uint8_t*)"\xd6\xd0\xce\xc4", 4)); // GBK "中文"
  assert(!txt_is_utf8((const uint8_t*)"\xf5\x80\x80\x80", 4));
}

static void test_misc(void) {
  assert(txt_percent(0, 0) == 0);
  assert(txt_percent(50, 200) == 25);
  assert(txt_percent(3000000000u, 4000000000u) == 75);
  assert(txt_path_hash("") != 0);
  assert(txt_path_hash("/a.txt") != txt_path_hash("/b.txt"));
  assert(playtime_key("/GBA/Game.gba") == playtime_key("/GBA/Game.txt"));
  assert(playtime_key("/GBA/Game.gba") != playtime_key("/GBA/Other.gba"));
  assert(playtime_key("/dir.x/Game") == txt_path_hash("/dir.x/Game"));
}

static char tmpdir[256];

static void hfile(char *out, const char *p) {
  sprintf(out, "%s%s", tmpdir, p);
}

static int hexists(const char *p) {
  char hp[512];
  struct stat st;
  hfile(hp, p);
  return !stat(hp, &st);
}

static void test_positions(void) {
  assert(txt_pos_load("/a.txt") == 0);
  txt_pos_save("/a.txt", 100);
  txt_pos_save("/b.txt", 200);
  txt_pos_save("/a.txt", 150);
  assert(txt_pos_load("/a.txt") == 150 && txt_pos_load("/b.txt") == 200);
  assert(!hexists("/.superfw/txtpos.bin.tmp"));

  // 64 files are kept, the oldest goes
  for (unsigned i = 0; i < 64; i++) {
    char fn[32];
    sprintf(fn, "/f%u.txt", i);
    txt_pos_save(fn, i + 1);
  }
  assert(txt_pos_load("/f63.txt") == 64 && txt_pos_load("/f0.txt") == 1);
  assert(txt_pos_load("/a.txt") == 0 && txt_pos_load("/b.txt") == 0);

  // Picture guides: own table, older places found in the text one
  txt_pos_save("/GBA/Game/", 7);
  assert(img_pos_load("/GBA/Game/") == 7);
  img_pos_save("/GBA/Game/", 3);
  assert(img_pos_load("/GBA/Game/") == 3);
  assert(img_pos_load("/GBA/Other/") == 0);

  // Settings
  assert(txt_cfg_load() == 0xFFFFFFFF);
  txt_cfg_save(0x1234);
  assert(txt_cfg_load() == 0x1234);
}

static void test_power_off(void) {
  // The power went off between the unlink and the rename: only the .tmp is there
  char a[512], b[512];
  txt_cfg_save(0xABCD);
  hfile(a, "/.superfw/txtcfg.bin");
  hfile(b, "/.superfw/txtcfg.bin.tmp");
  assert(!rename(a, b));
  assert(txt_cfg_load() == 0xABCD);          // read from the .tmp
  txt_cfg_save(0x5678);                      // puts it back first, then saves
  assert(txt_cfg_load() == 0x5678 && hexists("/.superfw/txtcfg.bin") && !hexists("/.superfw/txtcfg.bin.tmp"));

  // A .tmp half written (power off while writing it): the file is still the old one
  FILE *f = fopen(b, "wb");
  fputc(1, f);
  fclose(f);
  assert(txt_cfg_load() == 0x5678);
}

static void test_playtime(void) {
  const uint32_t k1 = playtime_key("/GBA/One.gba"), k2 = playtime_key("/GBA/Two.gba");
  assert(playtime_get(k1) == 0);
  assert(playtime_add(k1, 0) == 0 && !hexists("/.superfw/playtime.bin"));
  assert(playtime_add(k1, 60) == 60);
  assert(playtime_add(k2, 5) == 5);
  assert(playtime_add(k1, 30) == 90);
  assert(playtime_get(k1) == 90 && playtime_get(k2) == 5);

  // Full table: a new game takes the place of the least played one
  for (unsigned i = 0; i < 510; i++)
    playtime_add(1000 + i, 1000 + i);
  char hp[512];
  struct stat st;
  hfile(hp, "/.superfw/playtime.bin");
  assert(!stat(hp, &st) && st.st_size == 512 * 8);
  assert(playtime_add(77, 1) == 1);
  assert(playtime_get(k2) == 0 && playtime_get(k1) == 90 && playtime_get(77) == 1);
  assert(!stat(hp, &st) && st.st_size == 512 * 8);
}

int main(void) {
  strcpy(tmpdir, "/tmp/txtview_test_XXXXXX");
  assert(mkdtemp(tmpdir));
  char d[300];
  sprintf(d, "%s/.superfw", tmpdir);
  mkdir(d, 0755);
  fatfs_stub_root(tmpdir);

  test_lines();
  test_utf8();
  test_misc();
  test_positions();
  test_power_off();
  test_playtime();

  char cmd[300];
  sprintf(cmd, "rm -r '%s'", tmpdir);
  if (system(cmd))
    return 1;
  printf("txtview tests OK\n");
  return 0;
}
