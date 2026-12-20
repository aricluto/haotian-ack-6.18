#ifndef _FAKE_IO_H
#define _FAKE_IO_H
#include <stdlib.h>
#define MEMREMAP_WB 1
static inline void *memremap(unsigned long a, unsigned long s, int f) { (void)a; (void)f; return calloc(1, s); }
static inline void memunmap(void *p) { free(p); }
#endif
