/* SPDX-License-Identifier: MIT */
/* Use the pre-C23 conversion functions available on both runtimes.
 * On x86-64, off_t is always 64 bits. */
#if defined(__linux__) && defined(__x86_64__) && !defined(__ASSEMBLER__)
#include <features.h>
#ifdef __GLIBC_USE_C23_STRTOL
#undef __GLIBC_USE_C23_STRTOL
#define __GLIBC_USE_C23_STRTOL 0
#endif
#undef __USE_FILE_OFFSET64
#endif
