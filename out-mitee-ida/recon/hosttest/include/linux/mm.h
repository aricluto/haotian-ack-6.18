#ifndef _FAKE_MM_H
#define _FAKE_MM_H
#include <stdlib.h>
#include <linux/types.h>
#include <linux/rwsem.h>
#include <asm/pgtable.h>
#define PAGE_SHIFT 12
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#define PAGE_ALIGN(x) ((((unsigned long)(x)) + 4095UL) & ~4095UL)
struct page {
	int dummy;
	int refcount;
	phys_addr_t paddr;
};
static inline void get_page(struct page *p) { if (p) p->refcount++; }
void hosttest_put_page(struct page *p) __attribute__((weak));
static inline void put_page(struct page *p)
{
	if (p && hosttest_put_page)
		hosttest_put_page(p);
	else if (p && p->refcount > 0)
		p->refcount--;
}
struct page *hosttest_alloc_page(unsigned int gfp) __attribute__((weak));
static inline struct page *alloc_page(unsigned int gfp)
{
	struct page *p;

	if (hosttest_alloc_page)
		return hosttest_alloc_page(gfp);
	p = calloc(1, sizeof(*p));
	if (p)
		p->refcount = 1;
	return p;
}
static inline phys_addr_t page_to_phys(struct page *p) { return p->paddr; }

struct vm_area_struct {
	unsigned long vm_start;
	unsigned long vm_end;
	unsigned long vm_flags;
	pgprot_t vm_page_prot;
	unsigned long vm_pgoff;
	struct file *vm_file;
	void *vm_private_data;
};

#ifndef VM_DONTEXPAND
#define VM_DONTEXPAND	0x00040000UL
#endif
#ifndef VM_DONTDUMP
#define VM_DONTDUMP	0x04000000UL
#endif
#ifndef vma_pages
#define vma_pages(vma) (((vma)->vm_end - (vma)->vm_start) >> PAGE_SHIFT)
#endif
static inline void vm_flags_set(struct vm_area_struct *vma,
				unsigned long flags)
{
	vma->vm_flags |= flags;
}
struct mm_struct {
	struct rw_semaphore mmap_lock;
	struct vm_area_struct *host_vmas;
	unsigned int host_nr_vmas;
	struct file *exe_file;
};
struct file *get_mm_exe_file(struct mm_struct *mm);
static inline void mmap_read_lock(struct mm_struct *mm) { (void)mm; }
static inline void mmap_read_unlock(struct mm_struct *mm) { (void)mm; }
static inline struct vm_area_struct *find_vma(struct mm_struct *mm,
					      unsigned long addr)
{
	unsigned int i;

	for (i = 0; i < mm->host_nr_vmas; i++) {
		if (mm->host_vmas[i].vm_end > addr)
			return &mm->host_vmas[i];
	}
	return NULL;
}
bool hosttest_virt_addr_valid(const void *addr) __attribute__((weak));
static inline bool virt_addr_valid(const void *addr)
{
	return hosttest_virt_addr_valid ? hosttest_virt_addr_valid(addr) : false;
}
#endif
