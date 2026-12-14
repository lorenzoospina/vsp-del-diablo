// SPDX-License-Identifier: GPL-2.0-only
/* T618 (WINSOC): cache.asm reescrito en C con asm en linea (clang no ensambla armasm). */
#include <ntddk.h>
static __inline unsigned long long Line(void)
{
    unsigned long long ctr; __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    return 4ull << ((ctr >> 16) & 0xF);
}
VOID MwDcClean(PVOID Va, SIZE_T Length)
{
    unsigned long long l, a, e;
    if (Length) { l = Line(); a = (unsigned long long)Va & ~(l - 1); e = (unsigned long long)Va + Length;
        for (; a < e; a += l) __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory"); }
    __asm__ volatile("dsb sy" : : : "memory");
}
VOID MwDcCleanInvalidate(PVOID Va, SIZE_T Length)
{
    unsigned long long l, a, e;
    if (Length) { l = Line(); a = (unsigned long long)Va & ~(l - 1); e = (unsigned long long)Va + Length;
        for (; a < e; a += l) __asm__ volatile("dc civac, %0" : : "r"(a) : "memory"); }
    __asm__ volatile("dsb sy" : : : "memory");
}
