#ifndef _FAKE_VMALLOC_H
#define _FAKE_VMALLOC_H
#include <stdlib.h>
#include <string.h>
#include <linux/mm.h>
#include <linux/types.h>

#ifndef VM_MAP
#define VM_MAP 4
#endif
typedef unsigned long pgprot_t;
#ifndef PAGE_KERNEL
#define PAGE_KERNEL ((pgprot_t)0)
#endif

void *vmap(struct page **pages, unsigned int count, unsigned long flags,
	   pgprot_t prot);
void vunmap(const void *addr);
static inline void vfree(void *p) { free(p); }
static inline void *vmalloc_user(size_t s) { return calloc(1, s); }
static inline bool is_vmalloc_addr(const void *addr) { (void)addr; return false; }
#endif
