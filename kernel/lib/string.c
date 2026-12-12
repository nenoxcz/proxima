#include <stdint.h>
#include <stddef.h>
#include "kstring.h"

void* memcpy(void* dest, const void* src, size_t n) {
    uint64_t d = (uint64_t)dest;
    uint64_t s = (uint64_t)src;
    if ((d & 7) == 0 && (s & 7) == 0) {
        size_t qwords = n / 8;
        size_t bytes = n % 8;
        __asm__ volatile(
            "rep movsq\n\t"
            : "+D"(d), "+S"(s), "+c"(qwords)
            :
            : "memory"
        );
        if (bytes > 0) {
            __asm__ volatile(
                "rep movsb\n\t"
                : "+D"(d), "+S"(s), "+c"(bytes)
                :
                : "memory"
            );
        }
    } else {
        __asm__ volatile(
            "rep movsb\n\t"
            : "+D"(d), "+S"(s), "+c"(n)
            :
            : "memory"
        );
    }
    return dest;
}

void* memset(void* dest, int val, size_t n) {
    uint64_t d = (uint64_t)dest;
    uint64_t v = (uint8_t)val;
    uint64_t v64 = v | (v << 8) | (v << 16) | (v << 24) | (v << 32) | (v << 40) | (v << 48) | (v << 56);
    if ((d & 7) == 0) {
        size_t qwords = n / 8;
        size_t bytes = n % 8;
        __asm__ volatile(
            "rep stosq\n\t"
            : "+D"(d), "+c"(qwords)
            : "a"(v64)
            : "memory"
        );
        if (bytes > 0) {
            __asm__ volatile(
                "rep stosb\n\t"
                : "+D"(d), "+c"(bytes)
                : "a"(val)
                : "memory"
            );
        }
    } else {
        __asm__ volatile(
            "rep stosb\n\t"
            : "+D"(d), "+c"(n)
            : "a"(val)
            : "memory"
        );
    }
    return dest;
}

