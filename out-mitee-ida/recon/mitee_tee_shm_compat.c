// SPDX-License-Identifier: GPL-2.0-only
#include <linux/anon_inodes.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/overflow.h>
#include <linux/tee_core.h>
#include <linux/tee_drv.h>
#include <linux/vmalloc.h>
#include "mitee_tee_shm_compat.h"

static int mitee_shm_fop_release(struct inode *inode, struct file *filp)
{
	(void)inode;
	tee_shm_put(filp->private_data);
	return 0;
}

static int mitee_shm_fop_mmap(struct file *filp, struct vm_area_struct *vma)
{
	struct tee_shm *shm = filp->private_data;
	size_t size = vma->vm_end - vma->vm_start;
	unsigned long end_pgoff;
	unsigned long shm_pages;

	if (shm->flags & (TEE_SHM_USER_MAPPED | TEE_SHM_DMA_BUF))
		return -EINVAL;
	shm_pages = (shm->flags & TEE_SHM_POOL) ?
		    (shm->size >> PAGE_SHIFT) :
		    DIV_ROUND_UP(shm->size, PAGE_SIZE);
	if (check_add_overflow(vma->vm_pgoff, vma_pages(vma), &end_pgoff) ||
	    end_pgoff > shm_pages)
		return -EINVAL;
	if (shm->flags & TEE_SHM_POOL)
		return remap_pfn_range(vma, vma->vm_start,
				       (shm->paddr >> PAGE_SHIFT) + vma->vm_pgoff,
				       size, vma->vm_page_prot);
	if ((shm->flags & TEE_SHM_DYNAMIC) && shm->kaddr &&
	    is_vmalloc_addr(shm->kaddr))
		return remap_vmalloc_range(vma, shm->kaddr, vma->vm_pgoff);
	return -EINVAL;
}

static const struct file_operations mitee_tee_shm_fops = {
	.owner = THIS_MODULE,
	.release = mitee_shm_fop_release,
	.mmap = mitee_shm_fop_mmap,
};

int mitee_tee_shm_get_fd(struct tee_shm *shm)
{
	int fd;

	if (shm->id < 0)
		return -EINVAL;
	refcount_inc(&shm->refcount);
	fd = anon_inode_getfd("tee_shm", &mitee_tee_shm_fops, shm, O_RDWR);
	if (fd < 0)
		tee_shm_put(shm);
	return fd;
}

