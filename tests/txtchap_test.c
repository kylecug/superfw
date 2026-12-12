/*
 * Host tests for txtchap.c: which lines the text reader takes as chapter headings.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "txtchap.h"

static int heading(const char *line) {
  // As the reader calls it: the first 64 bytes of the line, and the length of the whole line
  const unsigned total = strlen(line), n = total < 64 ? total : 64;
  return txt_is_heading((const uint8_t*)line, n, total);
}

int main(void) {
  // Chinese: 第...章/回/节/卷/集/部/篇/话/幕/关
  assert(heading("第一章"));
  assert(heading("第十二章 风雪惊变"));
  assert(heading("第 一 回"));
  assert(heading("　　第三十二回　四女同舟何所望"));
  assert(heading("第100话"));
  assert(heading("第１２章"));                       // full width digits
  assert(heading("第五卷\r"));
  assert(!heading("第一次见面的时候，他还是个孩子，什么都不懂，整天跟在后面跑来跑去。"));
  assert(!heading("第一个"));                         // not a heading word after the number
  assert(!heading("第章"));

  // A Chinese number alone, or with a short title
  assert(heading("一"));
  assert(heading("一　青衫磊落险峰行"));
  assert(heading("十二：深宵怪客"));
  assert(heading("三、风波"));
  assert(!heading("12"));                             // Arabic numbers alone are page numbers
  assert(!heading("一二三四五"));                      // too long for a number
  assert(!heading("一个人走在路上"));

  // English
  assert(heading("Chapter 12"));
  assert(heading("CHAPTER XII: The Storm"));
  assert(heading("Part Two"));
  assert(heading("Book 3"));
  assert(heading("Prologue"));
  assert(heading("EPILOGUE."));
  assert(heading("Interlude: Night"));
  assert(heading("IV."));
  assert(heading("XII"));
  assert(!heading("Chapter one was long and dull, nobody liked it at all, not even the author."));
  assert(!heading("chapters"));
  assert(!heading("Party time"));
  assert(!heading("I"));                              // a lone "I" is a word, not a numeral
  assert(heading("II. The Road"));
  assert(!heading("I said it."));
  assert(!heading("MIX.ME"));
  assert(!heading(""));

  // Spaces
  unsigned i = 0;
  assert(txt_hd_space((const uint8_t*)"\xe3\x80\x80x", 4, &i) && i == 3);
  assert(!txt_hd_space((const uint8_t*)"x", 1, &i) && i == 3);

  printf("txtchap tests OK\n");
  return 0;
}
