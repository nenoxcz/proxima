/* Proxima msvcrt (stage 66): the pieces of musl's stdio_impl.h that its
 * vfprintf.c, vfscanf.c, floatscan.c and intscan.c use. A "FILE" here is either an
 * output sink (vfprintf: put()) or something being scanned (rpos... and uflow()). */
#ifndef PXCRT_STDIO_IMPL_H
#define PXCRT_STDIO_IMPL_H
#include <features.h>
#include <stdio.h>
#include <stdint.h>
typedef long long off_t;
struct _IO_FILE {
    /* output sink */
    void (*put)(struct _IO_FILE*, const char*, size_t);
    void* ctx;
    int err;
    /* scanning */
    int (*uflow)(struct _IO_FILE*);
    unsigned char *buf, *rpos, *rend, *shend;
    off_t shlim, shcnt;
};
#define ferror(f) ((f)->err)
#define __uflow(f) ((f)->uflow ? (f)->uflow(f) : EOF)
#define __toread(f) ((void)0)
#endif
