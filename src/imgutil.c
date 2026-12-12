/*
 * Picture helpers shared by the firmware image viewer and the in-game picture guides.
 */

#include "imgutil.h"

static unsigned rd_le(const uint8_t *p, unsigned n) {
  unsigned v = 0;
  for (unsigned i = 0; i < n; i++)
    v |= (unsigned)p[i] << (8 * i);
  return v;
}

// A color mask of a 32 bit BMP: which byte it picks (0..3), or -1 if it is not a whole byte.
static int mask_byte(unsigned m) {
  for (int b = 0; b < 4; b++)
    if (m == 0xFFU << (8 * b))
      return b;
  return -1;
}

bool bmp_parse(const uint8_t *hdr, unsigned len, t_bmpinfo *bi) {
  if (len < 54 || hdr[0] != 'B' || hdr[1] != 'M')
    return false;
  const unsigned comp = rd_le(&hdr[30], 4);
  const unsigned w = rd_le(&hdr[18], 4), hraw = rd_le(&hdr[22], 4);
  bi->off = rd_le(&hdr[10], 4);
  bi->dib = rd_le(&hdr[14], 4);
  bi->bpp = rd_le(&hdr[28], 2);
  bi->top = (hraw >> 31) != 0;                       // (negative height)
  const unsigned h = bi->top ? 0U - hraw : hraw;
  if (bi->dib < 40 || !w || !h || w > BMP_MAX_DIM || h > BMP_MAX_DIM || rd_le(&hdr[26], 2) != 1)
    return false;
  if (!(bi->bpp == 1 || bi->bpp == 4 || bi->bpp == 8 || bi->bpp == 24 || bi->bpp == 32))
    return false;
  bi->w = w;
  bi->h = h;
  bi->stride = ((bi->w * bi->bpp + 31) / 32) * 4;
  bi->ro = 2;
  bi->go = 1;
  bi->bo = 0;
  if (comp == 3 && bi->bpp == 32) {
    // The masks follow a 40 byte header, or are part of a bigger one: in both cases at byte 54
    if (len < 66)
      return false;
    const int r = mask_byte(rd_le(&hdr[54], 4)), g = mask_byte(rd_le(&hdr[58], 4)), b = mask_byte(rd_le(&hdr[62], 4));
    if (r < 0 || g < 0 || b < 0)
      return false;
    bi->ro = r;
    bi->go = g;
    bi->bo = b;
  }
  else if (comp != 0)
    return false;
  bi->npal = 0;
  if (bi->bpp <= 8) {
    bi->npal = rd_le(&hdr[46], 4);
    if (!bi->npal || bi->npal > (1U << bi->bpp))
      bi->npal = 1U << bi->bpp;
  }
  return true;
}

static inline bool is_dig(char c) { return c >= '0' && c <= '9'; }

int natural_cmp(const char *a, const char *b) {
  while (*a && *b) {
    if (is_dig(*a) && is_dig(*b)) {
      unsigned x = 0, y = 0;
      while (is_dig(*a)) x = x * 10 + *a++ - '0';
      while (is_dig(*b)) y = y * 10 + *b++ - '0';
      if (x != y)
        return x < y ? -1 : 1;
    } else {
      const int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a, cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b;
      if (ca != cb)
        return ca < cb ? -1 : 1;
      a++;
      b++;
    }
  }
  return *a ? 1 : *b ? -1 : 0;
}
