/*
 * Picture helpers shared by the firmware image viewer and the in-game picture guides.
 */

#ifndef _IMGUTIL_H_
#define _IMGUTIL_H_

#include <stdint.h>
#include <stdbool.h>

#define BMP_HDR_LEN      66     // Bytes of the file bmp_parse looks at (header and color masks)
#define BMP_MAX_DIM      8192   // Biggest width / height accepted

typedef struct {
  unsigned off;          // Where the pixels start
  unsigned dib;          // Size of the info header (the palette follows it)
  unsigned bpp;          // 1, 4, 8, 24 or 32
  unsigned w, h;
  unsigned stride;       // Bytes per row (4 byte aligned)
  unsigned npal;         // Palette entries (bpp <= 8)
  bool top;              // Rows stored top to bottom
  uint8_t ro, go, bo;    // Byte of each color in a 24 / 32 bit pixel
} t_bmpinfo;

// Checks a BMP header (len: bytes available, at least 54) and fills bi. False if it is not a BMP
// this firmware can show: 1/4/8/24 bit uncompressed, or 32 bit (uncompressed, or with color masks
// that pick whole bytes).
bool bmp_parse(const uint8_t *hdr, unsigned len, t_bmpinfo *bi);

// Natural order of file names, case does not matter ("2.bmp" before "10.bmp").
int natural_cmp(const char *a, const char *b);

#endif
