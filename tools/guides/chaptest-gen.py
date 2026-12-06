# Builds a host test of the reader's chapter detection (src/menu.c), to check txt files on a PC:
#   python chaptest-gen.py src/menu.c ct.c && gcc -O2 -o ct ct.c && ./ct file1.txt file2.txt ...
# Prints the number of chapters and the first and last few of them (-a: all of them).
import sys
BS = chr(92)
NL = BS + 'n'
s = open(sys.argv[1], encoding='utf-8').read()
i = s.index('static bool hd_space(')
j = s.index('static void txt_scan_chapters(void) {')
fn = s[i:j]
head = '''#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
static unsigned char buf[16000000];
#define TXT_BUF buf
#define TXT_CHAP_MAX 4096
static unsigned TXT_CHAP[TXT_CHAP_MAX];
static int txt_nchap;
static struct { unsigned len; } txt;
'''
main = '''
int main(int argc, char **argv) {
  bool all = false;
  for (int a = 1; a < argc; a++) {
    if (!strcmp(argv[a], "-a")) { all = true; continue; }
    FILE *f = fopen(argv[a], "rb");
    if (!f) continue;
    unsigned len = fread(buf, 1, sizeof(buf), f), p = 0;
    fclose(f);
    txt.len = len;
    txt_nchap = 0;
    bool body = true;
    int run = 0;
    while (p < len && txt_nchap < TXT_CHAP_MAX) {
      unsigned n = 0, e;
      while (n < 64 && p + n < len && buf[p + n] != 10) n++;
      e = p + n;
      while (e < len && buf[e] != 10) e++;
      if (txt_is_heading(&buf[p], n, e - p)) {
        if (body) run = txt_nchap;
        TXT_CHAP[txt_nchap++] = p;
        body = false;
      } else {
        for (unsigned k = 0; k < n && !body; k++)
          body = buf[p+k] != 32 && buf[p+k] != 9 && buf[p+k] != 13 && buf[p+k] != 0xE3 && buf[p+k] != 0x80;
        if (body) txt_chap_run(run);
      }
      p = e + 1;
    }
    if (!body) txt_chap_run(run);
    printf("%s: %d chapters" NL, argv[a], txt_nchap);
    for (int k = 0; k < txt_nchap; k++) {
      if (!all && k >= 4 && k < txt_nchap - 2) { if (k == 4) printf("  ..." NL); continue; }
      unsigned o = TXT_CHAP[k], q = o;
      while (q < len && q - o < 60 && buf[q] != 10 && buf[q] != 13) q++;
      printf("  %3d %.*s" NL, k + 1, (int)(q - o), (char*)&buf[o]);
    }
  }
  return 0;
}
'''.replace('NL', '"' + NL + '"')
open(sys.argv[2], 'w', encoding='utf-8').write(head + fn + main)
