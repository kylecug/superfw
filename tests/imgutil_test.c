/*
 * Host tests for imgutil.c: BMP header checks and the natural order of file names.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "imgutil.h"

static void put(uint8_t *p, unsigned v, unsigned n) {
  for (unsigned i = 0; i < n; i++)
    p[i] = v >> (8 * i);
}

static void mkhdr(uint8_t *h, int w, int hh, unsigned bpp, unsigned comp) {
  memset(h, 0, BMP_HDR_LEN);
  h[0] = 'B';
  h[1] = 'M';
  put(&h[10], 54 + (bpp <= 8 ? 4 << bpp : 0), 4);
  put(&h[14], 40, 4);
  put(&h[18], w, 4);
  put(&h[22], hh, 4);
  put(&h[26], 1, 2);
  put(&h[28], bpp, 2);
  put(&h[30], comp, 4);
}

static void test_bmp(void) {
  uint8_t h[BMP_HDR_LEN];
  t_bmpinfo bi;

  mkhdr(h, 240, 160, 8, 0);
  assert(bmp_parse(h, sizeof(h), &bi));
  assert(bi.w == 240 && bi.h == 160 && bi.bpp == 8 && bi.stride == 240 && bi.npal == 256 && !bi.top);
  put(&h[46], 16, 4);
  assert(bmp_parse(h, sizeof(h), &bi) && bi.npal == 16);
  put(&h[46], 999, 4);                                   // more colors than 8 bits: 256
  assert(bmp_parse(h, sizeof(h), &bi) && bi.npal == 256);

  mkhdr(h, 3, -2, 24, 0);                                // top to bottom, rows padded to 4 bytes
  assert(bmp_parse(h, sizeof(h), &bi) && bi.top && bi.h == 2 && bi.stride == 12);
  assert(bi.ro == 2 && bi.go == 1 && bi.bo == 0 && bi.npal == 0);

  mkhdr(h, 5, 5, 1, 0);
  assert(bmp_parse(h, sizeof(h), &bi) && bi.stride == 4 && bi.npal == 2);
  mkhdr(h, 5, 5, 4, 0);
  assert(bmp_parse(h, sizeof(h), &bi) && bi.stride == 4 && bi.npal == 16);

  // 32 bit with color masks: BGRA (usual) and RGBA, anything else is refused
  mkhdr(h, 4, 4, 32, 3);
  put(&h[54], 0x00FF0000, 4); put(&h[58], 0x0000FF00, 4); put(&h[62], 0x000000FF, 4);
  assert(bmp_parse(h, sizeof(h), &bi) && bi.ro == 2 && bi.go == 1 && bi.bo == 0);
  put(&h[54], 0x000000FF, 4); put(&h[62], 0x00FF0000, 4);
  assert(bmp_parse(h, sizeof(h), &bi) && bi.ro == 0 && bi.go == 1 && bi.bo == 2);
  put(&h[54], 0x0000F800, 4); put(&h[58], 0x000007E0, 4); put(&h[62], 0x0000001F, 4);
  assert(!bmp_parse(h, sizeof(h), &bi));                 // 5:6:5 masks
  assert(!bmp_parse(h, 60, &bi));                        // masks cut off
  mkhdr(h, 4, 4, 32, 0);
  assert(bmp_parse(h, 54, &bi) && bi.ro == 2);

  // Refused
  mkhdr(h, 4, 4, 24, 3);  assert(!bmp_parse(h, sizeof(h), &bi));   // masks on 24 bit
  mkhdr(h, 4, 4, 8, 1);   assert(!bmp_parse(h, sizeof(h), &bi));   // RLE
  mkhdr(h, 4, 4, 16, 0);  assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 0, 4, 8, 0);   assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 8193, 4, 8, 0); assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 4, 8193, 8, 0); assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 4, -8193, 8, 0); assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 4, (int)0x80000000, 8, 0); assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 8192, 8192, 32, 0); assert(bmp_parse(h, sizeof(h), &bi) && bi.stride == 32768);
  mkhdr(h, 4, 4, 8, 0); put(&h[14], 12, 4); assert(!bmp_parse(h, sizeof(h), &bi));   // OS/2 header
  mkhdr(h, 4, 4, 8, 0); put(&h[26], 2, 2); assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 4, 4, 8, 0); h[1] = 'A'; assert(!bmp_parse(h, sizeof(h), &bi));
  mkhdr(h, 4, 4, 8, 0); assert(!bmp_parse(h, 53, &bi));
}

static void test_natural(void) {
  assert(natural_cmp("2.bmp", "10.bmp") < 0);
  assert(natural_cmp("10.bmp", "2.bmp") > 0);
  assert(natural_cmp("Map.bmp", "map.bmp") == 0);
  assert(natural_cmp("a1b2", "a1b10") < 0);
  assert(natural_cmp("abc", "abcd") < 0);
  assert(natural_cmp("abcd", "abc") > 0);
  assert(natural_cmp("", "") == 0);
  assert(natural_cmp("007", "7") == 0);
  assert(natural_cmp("b", "A") > 0);
}

int main(void) {
  test_bmp();
  test_natural();
  printf("imgutil tests OK\n");
  return 0;
}
