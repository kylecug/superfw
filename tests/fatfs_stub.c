/*
 * FatFs on top of stdio, for the host tests: "/x/y" is <root>/x/y, with the root set by
 * fatfs_stub_root(). Only what the tested code uses (files, no directories listing).
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "fatfs/ff.h"

static char root[512] = ".";
unsigned fatfs_stub_writes;          // f_write calls (to check what gets written when)

void fatfs_stub_root(const char *r) {
  snprintf(root, sizeof(root), "%s", r);
}

static void hpath(char *out, const char *p) {
  snprintf(out, 1024, "%s%s", root, p);
}

static FILE *getf(FIL *fp) {
  FILE *f;
  memcpy(&f, fp->buf, sizeof(f));
  return f;
}

FRESULT f_open(FIL *fp, const TCHAR *path, BYTE mode) {
  char hp[1024];
  hpath(hp, path);
  struct stat st;
  const int exists = !stat(hp, &st);
  const char *m;
  if (mode & FA_CREATE_ALWAYS)
    m = (mode & FA_READ) ? "w+b" : "wb";
  else if (mode & FA_OPEN_ALWAYS) {
    if (!exists) {
      FILE *t = fopen(hp, "wb");
      if (!t)
        return FR_NO_PATH;
      fclose(t);
    }
    m = (mode & FA_WRITE) ? "r+b" : "rb";
  } else {
    if (!exists)
      return FR_NO_FILE;
    m = (mode & FA_WRITE) ? "r+b" : "rb";
  }
  FILE *f = fopen(hp, m);
  if (!f)
    return FR_NO_PATH;
  memset(fp, 0, sizeof(*fp));
  memcpy(fp->buf, &f, sizeof(f));
  return FR_OK;
}

FRESULT f_close(FIL *fp) {
  return fclose(getf(fp)) ? FR_DISK_ERR : FR_OK;
}

FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br) {
  *br = fread(buff, 1, btr, getf(fp));
  return FR_OK;
}

FRESULT f_write(FIL *fp, const void *buff, UINT btw, UINT *bw) {
  fatfs_stub_writes++;
  *bw = fwrite(buff, 1, btw, getf(fp));
  return *bw == btw ? FR_OK : FR_DISK_ERR;
}

FRESULT f_lseek(FIL *fp, FSIZE_t ofs) {
  return fseek(getf(fp), ofs, SEEK_SET) ? FR_DISK_ERR : FR_OK;
}

FRESULT f_unlink(const TCHAR *path) {
  char hp[1024];
  hpath(hp, path);
  return unlink(hp) ? FR_NO_FILE : FR_OK;
}

FRESULT f_rename(const TCHAR *path_old, const TCHAR *path_new) {
  char a[1024], b[1024];
  hpath(a, path_old);
  hpath(b, path_new);
  struct stat st;
  if (stat(a, &st))
    return FR_NO_FILE;
  if (!stat(b, &st))
    return FR_EXIST;            // (FatFs does not replace an existing file)
  return rename(a, b) ? FR_DENIED : FR_OK;
}

FRESULT f_mkdir(const TCHAR *path) {
  char hp[1024];
  hpath(hp, path);
  return mkdir(hp, 0755) ? FR_EXIST : FR_OK;
}
