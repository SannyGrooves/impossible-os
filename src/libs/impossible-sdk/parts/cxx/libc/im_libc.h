/* Internal declarations for the C library pieces supplied to the C++ runtime.
   No Windows header and no C runtime dependency; built on <impossible/base.h>. */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef IM_LIBC_PREFIX
/* Token-pasting helper (level 2) for optional test symbol prefixing. */
#define IM_LIBC_CAT2(a, b) a##b
/* Token-pasting helper (level 1) for optional test symbol prefixing. */
#define IM_LIBC_CAT(a, b) IM_LIBC_CAT2(a, b)
/* Prefixes a C library symbol name when IM_LIBC_PREFIX is defined for differential tests. */
#define IM_LIBC_SYM(name) IM_LIBC_CAT(IM_LIBC_PREFIX, name)
#else
/* Leaves a C library symbol name unprefixed in production builds. */
#define IM_LIBC_SYM(name) name
#endif

/* Out-of-memory error code matching Windows/POSIX ENOMEM. */
#ifndef IM_ENOMEM
#define IM_ENOMEM 12
#endif
/* Invalid-argument error code matching Windows/POSIX EINVAL. */
#ifndef IM_EINVAL
#define IM_EINVAL 22
#endif
/* Range error code matching Windows/POSIX ERANGE. */
#ifndef IM_ERANGE
#define IM_ERANGE 34
#endif

/* Marks an untyped pointer to bytes the program owns or asked for; expands to nothing in C and C++. */
#ifndef IM_MEMORY
#define IM_MEMORY
#endif

/* Returns the calling thread's errno slot without importing a C runtime DLL. */
int *IM_LIBC_SYM(_errno)(void);

/* Allocates size bytes aligned to at least 16 bytes via im_alloc. */
IM_MEMORY void *IM_LIBC_SYM(malloc)(size_t size);
/* Releases memory obtained from malloc, calloc, realloc, or aligned allocation. */
void IM_LIBC_SYM(free)(IM_MEMORY void *ptr);
/* Resizes an allocation, preserving existing bytes on failure. */
IM_MEMORY void *IM_LIBC_SYM(realloc)(IM_MEMORY void *ptr, size_t size);
/* Allocates zero-initialized storage for nmemb elements of size bytes with overflow check. */
IM_MEMORY void *IM_LIBC_SYM(calloc)(size_t nmemb, size_t size);
/* Allocates size bytes aligned to a power-of-two alignment via im_alloc. */
IM_MEMORY void *IM_LIBC_SYM(aligned_alloc)(size_t alignment, size_t size);
/* Windows-order aligned allocation wrapper around aligned_alloc. */
IM_MEMORY void *IM_LIBC_SYM(_aligned_malloc)(size_t size, size_t alignment);
/* Releases an allocation obtained from _aligned_malloc or aligned_alloc. */
void IM_LIBC_SYM(_aligned_free)(IM_MEMORY void *ptr);
/* Allocates aligned storage into *memptr, leaving *memptr unchanged on error. */
int IM_LIBC_SYM(posix_memalign)(IM_MEMORY void **memptr, size_t alignment, size_t size);

/* Finds the first occurrence of byte c within the first n bytes of s. */
IM_MEMORY void *IM_LIBC_SYM(memchr)(const IM_MEMORY void *s, int c, size_t n);
/* Returns the length of the NUL-terminated byte string s. */
size_t IM_LIBC_SYM(strlen)(const char *s);
/* Returns the length of s up to maxlen bytes. */
size_t IM_LIBC_SYM(strnlen)(const char *s, size_t maxlen);
/* Compares two NUL-terminated byte strings lexicographically as unsigned chars. */
int IM_LIBC_SYM(strcmp)(const char *a, const char *b);
/* Compares at most n bytes of two byte strings lexicographically as unsigned chars. */
int IM_LIBC_SYM(strncmp)(const char *a, const char *b, size_t n);
/* Copies NUL-terminated string src into dst. */
char *IM_LIBC_SYM(strcpy)(char *dst, const char *src);
/* Copies at most n bytes from src into dst, NUL-padding any remainder. */
char *IM_LIBC_SYM(strncpy)(char *dst, const char *src, size_t n);
/* Finds the first occurrence of character c in NUL-terminated string s. */
char *IM_LIBC_SYM(strchr)(const char *s, int c);
/* Finds the last occurrence of character c in NUL-terminated string s. */
char *IM_LIBC_SYM(strrchr)(const char *s, int c);
/* Writes a human-readable error message for errnum into buf. */
int IM_LIBC_SYM(strerror_s)(char *buf, size_t bufsz, int errnum);
/* Returns a pointer to the count of known system error numbers. */
int *IM_LIBC_SYM(__sys_nerr)(void);
/* Returns the length of the NUL-terminated wide string s. */
size_t IM_LIBC_SYM(wcslen)(const wchar_t *s);
/* Returns the length of wide string s up to maxlen code units. */
size_t IM_LIBC_SYM(wcsnlen)(const wchar_t *s, size_t maxlen);
/* Compares two NUL-terminated wide strings lexicographically. */
int IM_LIBC_SYM(wcscmp)(const wchar_t *a, const wchar_t *b);
/* Compares at most n wide characters of two wide strings. */
int IM_LIBC_SYM(wcsncmp)(const wchar_t *a, const wchar_t *b, size_t n);
/* Copies NUL-terminated wide string src into dst. */
wchar_t *IM_LIBC_SYM(wcscpy)(wchar_t *dst, const wchar_t *src);
/* Copies at most n wide characters from src into dst, NUL-padding any remainder. */
wchar_t *IM_LIBC_SYM(wcsncpy)(wchar_t *dst, const wchar_t *src, size_t n);
/* Finds the first occurrence of wide character c within n wide characters of s. */
wchar_t *IM_LIBC_SYM(wmemchr)(const wchar_t *s, wchar_t c, size_t n);
/* Compares n wide characters between a and b. */
int IM_LIBC_SYM(wmemcmp)(const wchar_t *a, const wchar_t *b, size_t n);
/* Copies n non-overlapping wide characters from src to dst. */
wchar_t *IM_LIBC_SYM(wmemcpy)(wchar_t *dst, const wchar_t *src, size_t n);
/* Copies n possibly overlapping wide characters from src to dst. */
wchar_t *IM_LIBC_SYM(wmemmove)(wchar_t *dst, const wchar_t *src, size_t n);
/* Fills n wide characters of dst with c. */
wchar_t *IM_LIBC_SYM(wmemset)(wchar_t *dst, wchar_t c, size_t n);

/* Returns the absolute value of double x (0 ULP exact). */
double IM_LIBC_SYM(fabs)(double x);
/* Returns the absolute value of float x (0 ULP exact). */
float IM_LIBC_SYM(fabsf)(float x);
/* Returns a double with the magnitude of x and the sign of y (0 ULP exact). */
double IM_LIBC_SYM(copysign)(double x, double y);
/* Returns a float with the magnitude of x and the sign of y (0 ULP exact). */
float IM_LIBC_SYM(copysignf)(float x, float y);
/* Returns the largest integer value not greater than x (0 ULP exact). */
double IM_LIBC_SYM(floor)(double x);
/* Returns the largest integer value not greater than float x (0 ULP exact). */
float IM_LIBC_SYM(floorf)(float x);
/* Returns the smallest integer value not less than x (0 ULP exact). */
double IM_LIBC_SYM(ceil)(double x);
/* Returns the smallest integer value not less than float x (0 ULP exact). */
float IM_LIBC_SYM(ceilf)(float x);
/* Rounds double x toward zero to an integer value (0 ULP exact). */
double IM_LIBC_SYM(trunc)(double x);
/* Rounds float x toward zero to an integer value (0 ULP exact). */
float IM_LIBC_SYM(truncf)(float x);
/* Extracts the base-2 exponent of double x (0 ULP exact). */
double IM_LIBC_SYM(logb)(double x);
/* Extracts the base-2 exponent of float x (0 ULP exact). */
float IM_LIBC_SYM(logbf)(float x);
/* Multiplies double x by 2^n (0 ULP exact). */
double IM_LIBC_SYM(scalbn)(double x, int n);
/* Multiplies float x by 2^n (0 ULP exact). */
float IM_LIBC_SYM(scalbnf)(float x, int n);
/* Multiplies double x by 2^exp (0 ULP exact). */
double IM_LIBC_SYM(ldexp)(double x, int exp);
/* Multiplies float x by 2^exp (0 ULP exact). */
float IM_LIBC_SYM(ldexpf)(float x, int exp);
/* Splits double x into a normalized fraction in [0.5, 1) and base-2 exponent *exp. */
double IM_LIBC_SYM(frexp)(double x, int *exp);
/* Splits float x into a normalized fraction in [0.5, 1) and base-2 exponent *exp. */
float IM_LIBC_SYM(frexpf)(float x, int *exp);

/* Parses a signed long integer from nptr in the given base, setting *endptr and errno on overflow. */
long IM_LIBC_SYM(strtol)(const char *nptr, char **endptr, int base);
/* Parses an unsigned long integer from nptr in the given base, setting *endptr and errno on overflow. */
unsigned long IM_LIBC_SYM(strtoul)(const char *nptr, char **endptr, int base);
/* Parses a signed long long integer from nptr in the given base. */
long long IM_LIBC_SYM(strtoll)(const char *nptr, char **endptr, int base);
/* Parses an unsigned long long integer from nptr in the given base. */
unsigned long long IM_LIBC_SYM(strtoull)(const char *nptr, char **endptr, int base);
/* Parses a float from nptr, setting *endptr and errno on range error. */
float IM_LIBC_SYM(strtof)(const char *nptr, char **endptr);
/* Parses a double from nptr, setting *endptr and errno on range error. */
double IM_LIBC_SYM(strtod)(const char *nptr, char **endptr);
/* Parses a long double from nptr, setting *endptr and errno on range error. */
long double IM_LIBC_SYM(strtold)(const char *nptr, char **endptr);

/* Parses a signed long integer from wide string nptr in the given base. */
long IM_LIBC_SYM(wcstol)(const wchar_t *nptr, wchar_t **endptr, int base);
/* Parses an unsigned long integer from wide string nptr in the given base. */
unsigned long IM_LIBC_SYM(wcstoul)(const wchar_t *nptr, wchar_t **endptr, int base);
/* Parses a signed long long integer from wide string nptr in the given base. */
long long IM_LIBC_SYM(wcstoll)(const wchar_t *nptr, wchar_t **endptr, int base);
/* Parses an unsigned long long integer from wide string nptr in the given base. */
unsigned long long IM_LIBC_SYM(wcstoull)(const wchar_t *nptr, wchar_t **endptr, int base);
/* Parses a float from wide string nptr. */
float IM_LIBC_SYM(wcstof)(const wchar_t *nptr, wchar_t **endptr);
/* Parses a double from wide string nptr. */
double IM_LIBC_SYM(wcstod)(const wchar_t *nptr, wchar_t **endptr);
/* Parses a long double from wide string nptr. */
long double IM_LIBC_SYM(wcstold)(const wchar_t *nptr, wchar_t **endptr);

/* Formats text into buf up to size bytes using a va_list. */
int IM_LIBC_SYM(vsnprintf)(char *buf, size_t size, const char *fmt, va_list ap);
/* Formats text into buf up to size bytes. */
int IM_LIBC_SYM(snprintf)(char *buf, size_t size, const char *fmt, ...);
/* Formats wide text into buf up to size wide characters using a va_list. */
int IM_LIBC_SYM(vswprintf)(wchar_t *buf, size_t size, const wchar_t *fmt, va_list ap);
/* Formats wide text into buf up to size wide characters. */
int IM_LIBC_SYM(swprintf)(wchar_t *buf, size_t size, const wchar_t *fmt, ...);

#ifdef __cplusplus
}
#endif
