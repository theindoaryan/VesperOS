// SPDX-License-Identifier: BSD-3-Clause
#include <string.h>
#include <stdlib.h>
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(n) :: "memory"); return r; }
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *a = d; const unsigned char *b = s;
    if (a == b || !n) return d;
    if (a < b) { while (n--) *a++ = *b++; } else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void *memset(void *d, int c, size_t n) { void *r = d; __asm__ volatile ("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *x = a, *y = b; for (; n; n--, x++, y++) if (*x != *y) return *x - *y; return 0; }
void *memchr(const void *s, int c, size_t n) { const unsigned char *p = s; for (; n; n--, p++) if (*p == (unsigned char)c) return (void *)p; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
int strncmp(const char *a, const char *b, size_t n) { for (; n; n--, a++, b++) { if (*a != *b) return (unsigned char)*a - (unsigned char)*b; if (!*a) return 0; } return 0; }
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
char *strncpy(char *d, const char *s, size_t n) { size_t i = 0; for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; return d; }
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
char *strncat(char *d, const char *s, size_t n) { char *r = d; d += strlen(d); while (n-- && *s) *d++ = *s++; *d = 0; return r; }
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
char *strrchr(const char *s, int c) { const char *r = 0; for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; } }
char *strstr(const char *h, const char *n) { size_t l = strlen(n); if (!l) return (char *)h; for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h; return 0; }
char *strdup(const char *s) { size_t n = strlen(s) + 1; char *p = malloc(n); if (p) memcpy(p, s, n); return p; }
char *strerror(int e) {
    switch (e) { case 1: return "Operation not permitted"; case 2: return "No such file or directory"; case 5: return "Input/output error";
    case 9: return "Bad file descriptor"; case 10: return "No child processes"; case 12: return "Out of memory"; case 13: return "Permission denied";
    case 17: return "File exists"; case 20: return "Not a directory"; case 21: return "Is a directory"; case 22: return "Invalid argument";
    case 24: return "Too many open files"; case 25: return "Inappropriate ioctl for device"; case 32: return "Broken pipe"; case 38: return "Function not implemented"; case 97: return "Address family not supported"; case 104: return "Connection reset by peer";
    case 106: return "Socket is already connected"; case 107: return "Socket is not connected"; case 110: return "Operation timed out"; case 111: return "Connection refused"; }
    return "Unknown error";
}
