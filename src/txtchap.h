/*
 * Chapter headings of the text reader.
 */

#ifndef _TXTCHAP_H_
#define _TXTCHAP_H_

#include <stdint.h>
#include <stdbool.h>

// Whether a line is a chapter heading. s: the start of the line (n bytes of it, UTF-8), total:
// length of the whole line. Chinese ("第十二章", "一　青衫磊落险峰行", "一：深宵怪客") and English
// ("Chapter 12", "Part Two", "Prologue", "IV.") headings.
bool txt_is_heading(const uint8_t *s, unsigned n, unsigned total);

// Skips one space (ASCII space, tab or the ideographic space) at s[*i]: true if there was one.
bool txt_hd_space(const uint8_t *s, unsigned n, unsigned *i);

#endif
