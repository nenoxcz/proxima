#ifndef PXCRT_ERRNO_H
#define PXCRT_ERRNO_H
#include <features.h>
#ifdef PXCRT_SELF
__declspec(dllexport)
#endif
int* _errno(void);
#define errno (*_errno())
/* Numbers as msvcrt has them */
#define EPERM 1
#define ENOENT 2
#define EINTR 4
#define EIO 5
#define EBADF 9
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOSPC 28
#define ESPIPE 29
#define EDOM 33
#define ERANGE 34
#define EILSEQ 42
#define EOVERFLOW 132
#endif
