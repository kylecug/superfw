/*
 * Chapter headings of the text reader (moved out of menu.c so they can be tested on the host).
 */

#include <string.h>

#include "txtchap.h"

#define SIZE_OPT __attribute__((optimize("Os")))

// Looks for chapter headings: "第...章/回/节/卷/集/部/篇/话/幕/关" (Chinese or Arabic numbers in between,
// spaces allowed), "Chapter ...", or a Chinese number alone or followed by a space and a short
// title ("一　青衫磊落险峰行"). Headings with no text between them are a table of contents: only the
// last one is kept. Reads the whole text once, the result is kept per file.
bool txt_hd_space(const uint8_t *s, unsigned n, unsigned *i) {
  if (*i < n && (s[*i] == ' ' || s[*i] == '\t')) {
    (*i)++;
    return true;
  }
  if (*i + 3 <= n && s[*i] == 0xE3 && s[*i + 1] == 0x80 && s[*i + 2] == 0x80) {    // Ideographic space
    *i += 3;
    return true;
  }
  return false;
}

// Next character (ASCII or three byte UTF-8), 0 at the end.
SIZE_OPT static unsigned hd_cp(const uint8_t *s, unsigned n, unsigned *i) {
  if (*i >= n)
    return 0;
  if (s[*i] < 0x80)
    return s[(*i)++];
  if ((s[*i] & 0xF0) == 0xE0 && *i + 3 <= n) {
    const unsigned cp = ((s[*i] & 0x0F) << 12) | ((s[*i + 1] & 0x3F) << 6) | (s[*i + 2] & 0x3F);
    *i += 3;
    return cp;
  }
  (*i)++;
  return 0xFFFF;
}

static bool hd_num(unsigned cp) {
  static const uint16_t nums[] = { 0x4E00, 0x4E8C, 0x4E09, 0x56DB, 0x4E94, 0x516D, 0x4E03, 0x516B,
    0x4E5D, 0x5341, 0x767E, 0x5343, 0x96F6, 0x3007, 0x4E24 };   // 一二三四五六七八九十百千零〇两
  if ((cp >= '0' && cp <= '9') || (cp >= 0xFF10 && cp <= 0xFF19))
    return true;
  for (unsigned k = 0; k < sizeof(nums) / sizeof(nums[0]); k++)
    if (cp == nums[k])
      return true;
  return false;
}

// Length of the word w (lower case) at the start of s, ignoring the case; 0 if it is not there.
SIZE_OPT static unsigned hd_word(const uint8_t *s, unsigned n, const char *w) {
  unsigned k = 0;
  for (; w[k]; k++)
    if (k >= n || (s[k] | 0x20) != w[k])
      return 0;
  return (k < n && (s[k] | 0x20) >= 'a' && (s[k] | 0x20) <= 'z') ? 0 : k;
}

// English headings: "Chapter 12", "CHAPTER XII: Title", "Part Two", "Book 3", "Prologue", "Epilogue",
// and a roman numeral alone ("IV."). Short lines only, and "Chapter" must be followed by a number
// or a capital ("Chapter one was long" is text).
SIZE_OPT static bool hd_english(const uint8_t *s, unsigned n, unsigned total) {
  static const char *const kw[] = { "chapter", "part", "book" };
  static const char *const solo[] = { "prologue", "epilogue", "preface", "interlude", "appendix" };
  if (total > 60)
    return false;
  for (unsigned j = 0; j < 3; j++) {
    const unsigned k = hd_word(s, n, kw[j]);
    if (k && k + 1 < n && s[k] == ' ')
      return (s[k + 1] >= '0' && s[k + 1] <= '9') || (s[k + 1] >= 'A' && s[k + 1] <= 'Z');
  }
  for (unsigned j = 0; j < 5; j++) {
    const unsigned k = hd_word(s, n, solo[j]);
    if (k)
      return k >= n || s[k] == '\r' || s[k] == ':' || s[k] == '.' || s[k] == '-' ||
             (k + 1 < n && s[k] == ' ' && ((s[k + 1] >= 'A' && s[k + 1] <= 'Z') || (s[k + 1] >= '0' && s[k + 1] <= '9')));
  }
  unsigned k = 0;
  while (k < n && k < 9 && s[k] && strchr("IVXLCDM", s[k]))
    k++;
  return k && k < 9 && (k > 1 || (k < n && s[k] == '.')) && (k >= n || s[k] == '.' || s[k] == '\r') &&
         (k + 1 >= n || s[k] != '.' || s[k + 1] == '\r' || s[k + 1] == ' ');
}

// s: the start of the line (n bytes of it), total: length of the whole line.
SIZE_OPT bool txt_is_heading(const uint8_t *s, unsigned n, unsigned total) {
  static const uint16_t ends[] = { 0x7AE0, 0x56DE, 0x8282, 0x5377, 0x96C6, 0x90E8, 0x7BC7,   // 章回节卷集部篇
                                   0x8BDD, 0x5E55, 0x5173 };                                // 话幕关
  unsigned i = 0;
  while (txt_hd_space(s, n, &i));
  const unsigned i0 = i;
  if (hd_english(&s[i], n - i, total))
    return true;
  const bool di = i + 3 <= n && s[i] == 0xE7 && s[i + 1] == 0xAC && s[i + 2] == 0xAC;     // 第
  if (di)
    i += 3;
  unsigned digits = 0;
  for (;;) {
    if (di && txt_hd_space(s, n, &i))
      continue;
    unsigned j = i;
    if (digits >= 10 || !hd_num(hd_cp(s, n, &j)))
      break;
    i = j;
    digits++;
  }
  if (!digits)
    return false;
  if (di) {
    const unsigned cp = hd_cp(s, n, &i);
    bool isend = false;
    for (unsigned k = 0; k < sizeof(ends) / sizeof(ends[0]); k++)
      isend |= cp == ends[k];
    if (!isend)
      return false;
  }
  else if (digits > 4 || (s[i0] >= '0' && s[i0] <= '9') ||
           (i0 + 3 <= n && s[i0] == 0xEF && s[i0 + 1] == 0xBC && s[i0 + 2] >= 0x90 && s[i0 + 2] <= 0x99))
    return false;          // (a number alone: Chinese numerals only, short)
  // After it: the end of the line, a space (and a short title), or a short line ("第一回中删去..." is text)
  if (i >= n || s[i] == '\r')
    return true;
  if (txt_hd_space(s, n, &i))
    return di || total <= 60;
  // A colon or 、 after the number, then a short title ("一：深宵怪客")
  if (s[i] == ':' || (i + 3 <= n && ((s[i] == 0xEF && s[i + 1] == 0xBC && s[i + 2] == 0x9A) ||
                                     (s[i] == 0xE3 && s[i + 1] == 0x80 && s[i + 2] == 0x81))))
    return total <= 48;
  return di && total <= 36;
}

