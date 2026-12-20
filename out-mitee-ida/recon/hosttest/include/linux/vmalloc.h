#ifndef _FAKE_VMALLOC_H
#define _FAKE_VMALLOC_H
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <linux/mm.h>
#ifndef VM_MAP
#define VM_MAP 4
#endif
#ifndef PAGE_KERNEL
#define PAGE_KERNEL ((pgprot_t)0)
#endif
void *vmap(struct page **pages, unsigned int count, unsigned long flags,
	   pgprot_t prot);
void vunmap(const void *addr);
struct vm_area_struct;
void *hosttest_vmalloc_user(size_t s) __attribute__((weak));
int hosttest_remap_vmalloc_range(struct vm_area_struct *vma, void *addr,
				 unsigned long pgoff)
	__attribute__((weak));
static inline void *vmalloc_user(size_t s)
{
	if (hosttest_vmalloc_user)
		return hosttest_vmalloc_user(s);
	return calloc(1, s);
}
static inline int remap_vmalloc_range(struct vm_area_struct *vma, void *addr,
				      unsigned long pgoff)
{
	if (hosttest_remap_vmalloc_range)
		return hosttest_remap_vmalloc_range(vma, addr, pgoff);
	return 0;
}
static inline void vfree(void *p) { free(p); }
bool hosttest_is_vmalloc_addr(const void *addr) __attribute__((weak));
static inline bool is_vmalloc_addr(const void *addr)
{
	return hosttest_is_vmalloc_addr ? hosttest_is_vmalloc_addr(addr) : false;
}
#endif
