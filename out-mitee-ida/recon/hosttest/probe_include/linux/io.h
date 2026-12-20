#ifndef _HOSTTEST_PROBE_IO_H
#define _HOSTTEST_PROBE_IO_H

#include <linux/types.h>

#define MEMREMAP_WB 1

void *memremap(phys_addr_t addr, size_t size, int flags);
void memunmap(void *addr);

#endif
