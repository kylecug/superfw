import sys
BS = chr(92)
NL = BS + 'n'
s = open(sys.argv[1], encoding='utf-8').read()
i = s.index('static bool hd_space(')
j = s.index('static void txt_scan_chapters(void) {')
fn = s[i:j]
main = '''
static unsigned char buf[8000000];
int main(int argc, char **argv) {
  for (int a = 1; a < argc; a++) {
    FILE *f = fopen(argv[a], "rb");
    if (!f) continue;
    unsigned len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    unsigned offs[4096], cnt = 0, p = 0;
    bool body = true;
    while (p < len && cnt < 4096) {
      unsigned n = 0, e;
      while (n < 64 && p + n < len && buf[p + n] != 10) n++;
      e = p + n;
      while (e < len && buf[e] != 10) e++;
      if (txt_is_heading(&buf[p], n, e - p)) {
        if (!body && cnt) cnt--;
        offs[cnt++] = p;
        body = false;
      } else {
        for (unsigned k = 0; k < n && !body; k++)
          body = buf[p+k] != 32 && buf[p+k] != 9 && buf[p+k] != 13 && buf[p+k] != 0xE3 && buf[p+k] != 0x80;
      }
      p = e + 1;
    }
    printf("%s|%u", argv[a], cnt);
    unsigned show[5] = {0, 1, 2, cnt > 1 ? cnt - 2 : 0, cnt ? cnt - 1 : 0};
    for (int k = 0; k < 5 && cnt; k++) {
      unsigned o = offs[show[k]], q = o;
      while (q < len && q - o < 40 && buf[q] != 10 && buf[q] != 13) q++;
      printf("|%.*s", (int)(q - o), (char*)&buf[o]);
    }
    printf("NL");
  }
  return 0;
}
'''.replace('NL', NL)
open(sys.argv[2], 'w', encoding='utf-8').write('#include <stdio.h>\n#include <string.h>\n#include <stdint.h>\n#include <stdbool.h>\n' + fn + main)
