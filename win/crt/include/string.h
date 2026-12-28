#ifndef PXCRT_STRING_H
#define PXCRT_STRING_H
#include <stddef.h>
void* memcpy(void* __restrict, const void* __restrict, size_t); void* memmove(void*, const void*, size_t);
void* memset(void*, int, size_t); int memcmp(const void*, const void*, size_t); void* memchr(const void*, int, size_t);
size_t strlen(const char*); size_t strnlen(const char*, size_t); char* strchr(const char*, int); char* strrchr(const char*, int);
int strcmp(const char*, const char*); int strncmp(const char*, const char*, size_t);
char* strcpy(char* __restrict, const char* __restrict); char* strncpy(char* __restrict, const char* __restrict, size_t);
char* strerror(int);
#endif
