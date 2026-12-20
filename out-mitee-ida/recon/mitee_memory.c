// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include <linux/device.h>
#include <asm/memory.h>
#include <asm/pgtable.h>
#include "mitee_memory.h"
#include "mitee_tee.h"

extern int mitee_tee_call(struct mitee_tee *tee, void *args, size_t size);
extern int ghd_rm_get_vmid(u32 vm_name, u16 *vmid);
extern int ghd_rm_mem_share(u8 mem_type, u8 flags, u32 label,
			    void *acl_desc, void *sgl_desc,
			    void *mem_attr_desc, u32 *handle);
extern int ghd_rm_mem_reclaim(u32 handle, u8 flags);
extern int hyp_assign_table(struct sg_table *table, u32 *source_vm_list,
			    int source_nelems, int *dest_vmids, int *dest_perms,
			    int dest_nelems);

/*
 * Wire layouts of the Gunyah resource-manager ACL/SGL descriptors. These
 * match include/qcom-vendor/linux/gunyah/gh_rm_drv.h in the 6.18 tree
 * (packed ACL entries, 6-byte SGL header followed by packed 16-byte entries).
 */
struct mitee_gh_acl_entry {
	u16 vmid;
	u8 perms;
	u8 reserved;
} __packed;

struct mitee_gh_acl_desc {
	u32 n_acl_entries;
	struct mitee_gh_acl_entry acl_entries[];
} __packed;

struct mitee_gh_sgl_entry {
	u64 ipa_base;
	u64 size;
} __packed;

struct mitee_gh_sgl_desc {
	u32 n_sgl_entries;
	u16 reserved;
	struct mitee_gh_sgl_entry sgl_entries[];
};

int mitee_memory_init(struct mitee_tee *tee)
{
	if (!tee)
		return -EINVAL;
	mutex_init(&tee->memory.lock);
	INIT_LIST_HEAD(&tee->memory.entries);
	INIT_LIST_HEAD(&tee->memory.pending_vm);
	tee->memory.tee = tee;
	tee->memory.reclaim_wq = alloc_workqueue("mitee-reclaim",
						 WQ_MEM_RECLAIM | WQ_UNBOUND, 1);
	if (!tee->memory.reclaim_wq)
		return -ENOMEM;
	return 0;
}

int mitee_memory_close(struct mitee_shm_registry *reg)
{
	int ret;

	mutex_lock(&reg->lock);
	reg->closed = true;
	mutex_unlock(&reg->lock);
	if (reg->reclaim_wq)
		flush_workqueue(reg->reclaim_wq);
	mutex_lock(&reg->lock);
	ret = (list_empty(&reg->entries) && list_empty(&reg->pending_vm)) ? 0 : -EBUSY;
	if (!ret && reg->reclaim_wq) {
		destroy_workqueue(reg->reclaim_wq);
		reg->reclaim_wq = NULL;
	}
	mutex_unlock(&reg->lock);
	return ret;
}

struct tee_shm *mitee_memory_alloc_owned(struct tee_context *ctx, size_t size)
{
	struct mitee_tee *tee;
	struct mitee_vm_backing *backing;
	struct tee_shm *shm;

	if (!ctx || !ctx->teedev)
		return ERR_PTR(-EINVAL);
	tee = tee_get_drvdata(ctx->teedev);
	if (!size || size > 0x4000000UL)
		return ERR_PTR(-EINVAL);
	backing = kzalloc(sizeof(*backing), GFP_KERNEL);
	if (!backing)
		return ERR_PTR(-ENOMEM);
	backing->addr = vmalloc_user(PAGE_ALIGN(size));
	if (!backing->addr) {
		kfree(backing);
		return ERR_PTR(-ENOMEM);
	}
	refcount_set(&backing->refs, 1);
	backing->ctx = ctx;
	backing->size = size;
	mutex_lock(&tee->memory.lock);
	if (tee->memory.closed || !tee->published) {
		mutex_unlock(&tee->memory.lock);
		mitee_vm_backing_put(backing);
		return ERR_PTR(-ESHUTDOWN);
	}
	list_add_tail(&backing->pending, &tee->memory.pending_vm);
	mutex_unlock(&tee->memory.lock);
	shm = tee_shm_register_kernel_buf(ctx, backing->addr, size);
	mutex_lock(&tee->memory.lock);
	if (!backing->closing)
		list_del(&backing->pending);
	mutex_unlock(&tee->memory.lock);
	if (!IS_ERR(shm) && !backing->closing) {
		tee_shm_put(shm);
		shm = ERR_PTR(-EINVAL);
	}
	if (!IS_ERR(shm) && shm->id < 0) {
		struct tee_device *teedev = ctx->teedev;
		int id;

		mutex_lock(&teedev->mutex);
		id = idr_alloc(&teedev->idr, shm, 1, 0, GFP_KERNEL);
		mutex_unlock(&teedev->mutex);
		if (id < 0) {
			tee_shm_put(shm);
			shm = ERR_PTR(id);
		} else {
			shm->id = id;
		}
	}
	mitee_vm_backing_put(backing);
	return shm;
}

static __always_inline int mitee_memory_check_user_range(unsigned long start, unsigned long size)
{
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;
	unsigned long end = start + size;
	unsigned long addr = start;
	int ret = 0;

	if (!mm)
		return -EINVAL;
	if (end < start)
		return -EINVAL;
	/*
	 * 6.18 adaptation: the stock module walks current->mm's maple tree
	 * with mas_find() and calls down_read()/up_read() directly. Use the
	 * exported find_vma() under mmap_read_lock(); the loop checks the
	 * same full-coverage and MT_NORMAL pte attribute conditions.
	 */
	down_read(&mm->mmap_lock);
	while (addr < end) {
		vma = find_vma(mm, addr);
		if (!vma || vma->vm_start > addr) {
			ret = -EINVAL;
			break;
		}
		if ((pgprot_val(vma->vm_page_prot) & PTE_ATTRINDX_MASK) !=
		    PTE_ATTRINDX(MT_NORMAL)) {
			ret = -EINVAL;
			break;
		}
		addr = vma->vm_end;
	}
	up_read(&mm->mmap_lock);
	return ret;
}

int mitee_memory_register(struct tee_context *ctx, struct tee_shm *shm,
			  struct page **pages, size_t num_pages,
			  unsigned long start)
{
	struct mitee_tee *tee;
	struct mitee_shm_registry *reg;
	struct mitee_memory *mem;
	struct mitee_vm_backing *backing;
	struct mitee_gh_acl_desc *acl;
	struct mitee_gh_sgl_desc *sgl;
	struct scatterlist *sg;
	unsigned long total;
	size_t i, nents;
	u32 source_vmid;
	int dest_vmids[2];
	int dest_perms[2] = { 6, 6 };
	int ret;

	if (!ctx || !ctx->teedev)
		return -EINVAL;
	tee = tee_get_drvdata(ctx->teedev);
	if (!tee)
		return -EINVAL;
	reg = &tee->memory;
	if (ctx->teedev == tee->supplicant)
		return -EACCES;
	if ((num_pages >> 32) != 0 || !pages || !num_pages || !tee->published)
		return -EINVAL;
	if (!shm)
		return -EINVAL;
	if (shm->offset > PAGE_SIZE - 1)
		return -EINVAL;
	total = num_pages << PAGE_SHIFT;
	if (shm->size > total - shm->offset)
		return -EINVAL;

	if (shm->flags & TEE_SHM_USER_MAPPED) {
		ret = mitee_memory_check_user_range(start, total);
		if (ret)
			return ret;
	/*
	 * Stock inlined virt_addr_valid()/pfn_is_map_memory() for the
	 * linear-map check; 6.18 exposes the same virt_addr_valid() macro.
	 */
	} else if (!virt_addr_valid((const void *)start) &&
		   !is_vmalloc_addr((const void *)start)) {
		return -EINVAL;
	}

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	if (!mem)
		return -ENOMEM;
	INIT_LIST_HEAD(&mem->link);
	mem->pages = kmemdup(pages, num_pages * sizeof(*pages), GFP_KERNEL);
	if (!mem->pages) {
		kfree(mem);
		return -ENOMEM;
	}
	/* Stock performs the compound_head/refcount inc inline; get_page()
	 * is the 6.18 equivalent and is paired with put_page() in cleanup. */
	for (i = 0; i < num_pages; i++)
		get_page(pages[i]);
	mem->count = num_pages;
	ret = sg_alloc_table_from_pages_segment(&mem->sg, pages,
						(unsigned int)num_pages, 0,
						total, UINT_MAX, GFP_KERNEL);
	if (ret)
		goto err_pages;

	ret = ghd_rm_get_vmid(GH_PRIMARY_VM, &mem->self_vmid);
	if (ret)
		goto err_sg;
	ret = ghd_rm_get_vmid(tee->owner.control.peer_name, &mem->peer_vmid);
	if (ret)
		goto err_sg;

	nents = mem->sg.nents;
	acl = kzalloc(sizeof(*acl) + 2 * sizeof(acl->acl_entries[0]),
		      GFP_KERNEL);
	sgl = kzalloc(sizeof(*sgl) + nents * sizeof(sgl->sgl_entries[0]),
		      GFP_KERNEL);
	if (!acl || !sgl) {
		ret = -ENOMEM;
		goto err_acl_sgl;
	}
	acl->n_acl_entries = 2;
	acl->acl_entries[0].vmid = mem->self_vmid;
	acl->acl_entries[0].perms = 6;
	acl->acl_entries[1].vmid = mem->peer_vmid;
	acl->acl_entries[1].perms = 6;
	sgl->n_sgl_entries = (u32)nents;
	sg = mem->sg.sgl;
	for (i = 0; i < nents; i++, sg = sg_next(sg)) {
		sgl->sgl_entries[i].ipa_base = sg_phys(sg);
		sgl->sgl_entries[i].size = sg->length;
	}

	mutex_lock(&reg->lock);
	if (reg->closed || !tee->published) {
		ret = -ESHUTDOWN;
		goto err_unlock_acl_sgl;
	}
	if (!(shm->flags & TEE_SHM_USER_MAPPED) &&
	    is_vmalloc_addr((const void *)start)) {
		list_for_each_entry(backing, &reg->pending_vm, pending) {
			if (backing->ctx == ctx &&
			    backing->addr == (void *)start &&
			    backing->size == shm->size) {
				backing->closing = true;
				refcount_inc(&backing->refs);
				mem->owned_vm = backing;
				shm->kaddr = backing->addr;
				list_del(&backing->pending);
				break;
			}
		}
		if (!mem->owned_vm) {
			ret = -EINVAL;
			goto err_unlock_acl_sgl;
		}
	}

	source_vmid = mem->self_vmid;
	dest_vmids[0] = mem->self_vmid;
	dest_vmids[1] = mem->peer_vmid;
	ret = hyp_assign_table(&mem->sg, &source_vmid, 1, dest_vmids,
			       dest_perms, 2);
	if (ret) {
		/* Stock keeps the entry as retired/uncertain on literal -99. */
		if (ret == -99) {
			mem->registered = 1;
			mem->retired = true;
			mem->uncertain = true;
			list_add_tail(&mem->link, &reg->entries);
			mutex_unlock(&reg->lock);
			kfree(acl);
			kfree(sgl);
			return ret;
		}
		goto err_unlock_acl_sgl;
	}

	mem->assigned = true;
	ret = ghd_rm_mem_share(0 /* GH_RM_MEM_TYPE_NORMAL */, 0, 0, acl, sgl,
			       NULL, &mem->handle);
	if (ret) {
		if (mitee_memory_reclaim(reg, mem) != 0) {
			mem->retired = true;
			mem->registered = 1;
			list_add_tail(&mem->link, &reg->entries);
			mutex_unlock(&reg->lock);
			kfree(acl);
			kfree(sgl);
			return ret;
		}
		goto err_unlock_acl_sgl;
	}

	mem->shm = shm;
	mem->shared = true;
	mem->registered = 1;
	mem->notify = true;
	shm->sec_world_id = mem->handle;
	list_add_tail(&mem->link, &reg->entries);
	mutex_unlock(&reg->lock);
	kfree(acl);
	kfree(sgl);
	return 0;

err_unlock_acl_sgl:
	mutex_unlock(&reg->lock);
err_acl_sgl:
	kfree(acl);
	kfree(sgl);
err_sg:
	sg_free_table(&mem->sg);
err_pages:
	for (i = 0; i < mem->count; i++)
		put_page(mem->pages[i]);
	kfree(mem->pages);
	if (mem->owned_vm)
		mitee_vm_backing_put(mem->owned_vm);
	kfree(mem);
	return ret;
}

int mitee_memory_unregister(struct tee_context *ctx, struct tee_shm *shm)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_shm_registry *reg = &tee->memory;
	struct mitee_memory *mem;
	int ret = -ENOENT;

	mutex_lock(&reg->lock);
	list_for_each_entry(mem, &reg->entries, link) {
		if (mem->registered == 1 && !mem->retired && mem->shm == shm) {
			if (!reg->reclaim_wq) {
				ret = -ESHUTDOWN;
				break;
			}
			INIT_WORK(&mem->work, mitee_memory_reclaim_work);
			mem->registry = reg;
			mem->shm = NULL;
			mem->retired = true;
			queue_work(reg->reclaim_wq, &mem->work);
			ret = 0;
			break;
		}
	}
	mutex_unlock(&reg->lock);
	return ret;
}

int mitee_memory_track(void *data, struct tee_shm *shm)
{
	struct mitee_shm_registry *reg = data;
	struct mitee_memory *mem;

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	if (!mem)
		return -ENOMEM;
	mem->shm = shm;
	mutex_lock(&reg->lock);
	if (reg->closed) {
		kfree(mem);
		mutex_unlock(&reg->lock);
		return -ESHUTDOWN;
	}
	list_add_tail(&mem->link, &reg->entries);
	mutex_unlock(&reg->lock);
	return 0;
}

void mitee_memory_untrack(void *data, struct tee_shm *shm)
{
	struct mitee_shm_registry *reg = data;
	struct mitee_memory *mem, *tmp;

	mutex_lock(&reg->lock);
	list_for_each_entry_safe(mem, tmp, &reg->entries, link) {
		if (mem->shm == shm && !mem->registered) {
			list_del(&mem->link);
			mutex_unlock(&reg->lock);
			kfree(mem);
			return;
		}
	}
	mutex_unlock(&reg->lock);
}

struct tee_shm *mitee_memory_get(struct mitee_shm_registry *reg, u64 id, bool by_handle)
{
	struct mitee_memory *mem;

	if (id == (by_handle ? ~0ULL : 0ULL))
		return NULL;
	mutex_lock(&reg->lock);
	if (reg->closed) {
		mutex_unlock(&reg->lock);
		return ERR_PTR(-EINVAL);
	}
	list_for_each_entry(mem, &reg->entries, link) {
		if (mem->retired || !!(mem->registered) != by_handle)
			continue;
		if (by_handle) {
			if (id != mem->handle)
				continue;
		} else {
			if (id != (u64)(unsigned long)mem->shm)
				continue;
		}
		if (refcount_inc_not_zero(&mem->shm->refcount)) {
			mutex_unlock(&reg->lock);
			return mem->shm;
		}
		break;
	}
	mutex_unlock(&reg->lock);
	return ERR_PTR(-EINVAL);
}

void mitee_vm_backing_put(struct mitee_vm_backing *backing)
{
	if (!backing)
		return;
	if (refcount_dec_and_test(&backing->refs)) {
		vfree(backing->addr);
		kfree(backing);
	}
}

void mitee_memory_free(struct mitee_memory *mem)
{
	size_t i;

	if (mem->pages) {
		for (i = 0; i < mem->count; i++)
			put_page(mem->pages[i]);
		kfree(mem->pages);
		sg_free_table(&mem->sg);
	}
	if (mem->owned_vm)
		mitee_vm_backing_put(mem->owned_vm);
	kfree(mem);
}

int mitee_memory_rpc_add(struct mitee_shm_registry *reg, struct tee_shm *shm, u32 type)
{
	struct mitee_memory *mem;
	int ret = -EINVAL;

	mutex_lock(&reg->lock);
	if (!reg->closed) {
		list_for_each_entry(mem, &reg->entries, link) {
			if (mem->registered || mem->retired || mem->shm != shm)
				continue;
			if (mem->rpc_owned)
				break;
			mem->rpc_type = type;
			mem->rpc_owned = true;
			ret = 0;
			break;
		}
	}
	mutex_unlock(&reg->lock);
	return ret;
}

struct tee_shm *mitee_memory_rpc_take(struct mitee_shm_registry *reg, u64 shm_raw, u32 type)
{
	struct mitee_memory *mem;

	if (!shm_raw)
		return ERR_PTR(-EINVAL);
	mutex_lock(&reg->lock);
	if (!reg->closed) {
		list_for_each_entry(mem, &reg->entries, link) {
			if (mem->registered || mem->retired || !mem->rpc_owned ||
			    mem->rpc_type != type)
				continue;
			if ((u64)(unsigned long)mem->shm != shm_raw)
				continue;
			mem->rpc_owned = false;
			mutex_unlock(&reg->lock);
			return mem->shm;
		}
	}
	mutex_unlock(&reg->lock);
	return ERR_PTR(-EINVAL);
}


int mitee_memory_reclaim(struct mitee_shm_registry *reg, struct mitee_memory *mem);
void mitee_memory_reclaim_work(struct work_struct *work);

int mitee_memory_reclaim(struct mitee_shm_registry *reg, struct mitee_memory *mem)
{
	struct mitee_tee *tee = reg->tee;
	u8 args[224] = {};
	u32 source_vmids[2];
	int dest_vmids[1];
	int dest_perms[1] = { 7 };
	int source_nelems, ret;

	if (mem->uncertain)
		return -99;
	if (mem->notify) {
		memset(args, 0, sizeof(args));
		*(u32 *)(args + 0) = 5;
		*(u32 *)(args + 0x1c) = 1;
		*(u32 *)(args + 0x20) = 5;
		*(u64 *)(args + 0x38) = mem->handle;
		ret = mitee_tee_call(tee, args, sizeof(args));
		if (ret)
			return ret;
		if (*(u32 *)(args + 0x14))
			dev_warn(tee->dev,
				 "SHM unregister GP status %#x origin %u; checking RM reclaim\n",
				 *(u32 *)(args + 0x14), *(u32 *)(args + 0x18));
		mem->notify = false;
	}
	if (mem->shared) {
		ret = ghd_rm_mem_reclaim(mem->handle, 0);
		if (ret)
			return ret;
		mem->shared = false;
	}
	if (mem->assigned) {
		if (mem->release_folio) {
			source_vmids[0] = mem->peer_vmid;
			source_nelems = 1;
		} else {
			source_vmids[0] = mem->self_vmid;
			source_vmids[1] = mem->peer_vmid;
			source_nelems = 2;
		}
		dest_vmids[0] = mem->self_vmid;
		ret = hyp_assign_table(&mem->sg, source_vmids, source_nelems,
				       dest_vmids, dest_perms, 1);
		if (ret)
			return ret;
		mem->assigned = false;
	}
	return 0;
}

void mitee_memory_reclaim_work(struct work_struct *work)
{
	struct mitee_memory *mem = container_of(work, struct mitee_memory, work);
	struct mitee_shm_registry *reg = mem->registry;
	struct mitee_tee *tee = reg->tee;
	int ret;

	ret = mitee_memory_reclaim(reg, mem);
	mutex_lock(&reg->lock);
	if (ret) {
		mutex_unlock(&reg->lock);
		dev_err(tee->dev, "SHM reclaim failed: %d; page references retained\n", ret);
		return;
	}
	list_del(&mem->link);
	mutex_unlock(&reg->lock);
	mitee_memory_free(mem);
}

