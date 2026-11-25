#pragma once
// Force-included into mupdf: the Kindle's glibc (2.12) predates getentropy (2.25). Must not pull
// in libc headers beyond features.h - mupdf has static functions that clash with e.g. read().
#include <features.h>
#if defined(__GLIBC__) && (__GLIBC__ < 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ < 25))
#ifdef __cplusplus
extern "C"
#endif
int getentropy(void *buf, __SIZE_TYPE__ len);
#endif
