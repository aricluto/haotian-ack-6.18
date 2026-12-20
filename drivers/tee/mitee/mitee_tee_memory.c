// SPDX-License-Identifier: GPL-2.0-only
/* Haotian page sharing 0x46d8, unregister 0x4eac and handle lookup 0x4594. */
#include <linux/err.h>
#include <linux/mm.h>
#include <linux/overflow.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/sizes.h>
#include <linux/vmalloc.h>
#include <asm/pgtable.h>
#include <soc/qcom/secure_buffer.h>
#include "mitee_tee.h"
#include "../tee_private.h"

struct mitee_vm_backing {
	struct list_head pending;
	refcount_t refs;
	struct tee_context *ctx;
	void *addr;
	size_t size;
	bool claimed;
};

static void mitee_vm_backing_put(struct mitee_vm_backing *backing)
{
	if (backing && refcount_dec_and_test(&backing->refs)) {
		vfree(backing->addr);
		kfree(backing);
	}
}

struct mitee_memory {
	struct list_head link;
	struct work_struct reclaim_work;
	struct mitee_shm_registry *registry;
	struct tee_shm *shm;
	struct sg_table sgt;
	struct page **pages;
	size_t count;
	gh_memparcel_handle_t handle;
	gh_vmid_t self;
	gh_vmid_t peer;
	bool dynamic;
	bool assigned;
	bool shared;
	bool retired;
	bool notify;
	bool lend;
	bool uncertain;
	bool rpc_owned;
	u32 rpc_type;
	struct mitee_vm_backing *owned_vm;
};

int mitee_memory_init(struct mitee_tee *tee)
{
	mutex_init(&tee->memory.lock);
	INIT_LIST_HEAD(&tee->memory.entries);
	INIT_LIST_HEAD(&tee->memory.pending_vm);
	tee->memory.tee = tee;
	tee->memory.reclaim_wq = alloc_workqueue("mitee-reclaim", WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	return tee->memory.reclaim_wq ? 0 : -ENOMEM;
}

struct tee_shm *mitee_memory_alloc_owned(struct tee_context *ctx, size_t size)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_shm_registry *memory = &tee->memory;
	struct mitee_vm_backing *backing;
	struct tee_shm *shm;

	if (!size || size > SZ_64M || size > SIZE_MAX - (PAGE_SIZE - 1))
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
	mutex_lock(&memory->lock);
	if (memory->closed || !READ_ONCE(tee->ready)) {
		mutex_unlock(&memory->lock);
		mitee_vm_backing_put(backing);
		return ERR_PTR(-ESHUTDOWN);
	}
	list_add_tail(&backing->pending, &memory->pending_vm);
	mutex_unlock(&memory->lock);
	/* The registration callback claims backing before any ownership change.
	 * Its own reference survives a failed/uncertain grant or ID/fd unwind.
	 */
	shm = tee_shm_register_kernel_buf_with_id(ctx, backing->addr, size);
	mutex_lock(&memory->lock);
	if (!backing->claimed)
		list_del(&backing->pending);
	mutex_unlock(&memory->lock);
	if (!IS_ERR(shm) && !backing->claimed) {
		tee_shm_put(shm);
		shm = ERR_PTR(-EINVAL);
	}
	mitee_vm_backing_put(backing);
	return shm;
}

int mitee_memory_track(void *data, struct tee_shm *shm)
{
	struct mitee_shm_registry *memory = data;
	struct mitee_memory *entry;
	int ret = 0;

	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return -ENOMEM;
	entry->shm = shm;
	mutex_lock(&memory->lock);
	if (memory->closed) {
		ret = -ESHUTDOWN;
		kfree(entry);
	} else {
		list_add_tail(&entry->link, &memory->entries);
	}
	mutex_unlock(&memory->lock);
	return ret;
}

void mitee_memory_untrack(void *data, struct tee_shm *shm)
{
	struct mitee_shm_registry *memory = data;
	struct mitee_memory *entry;

	mutex_lock(&memory->lock);
	list_for_each_entry(entry, &memory->entries, link) {
		if (entry->shm == shm && !entry->dynamic) {
			list_del(&entry->link);
			kfree(entry);
			break;
		}
	}
	mutex_unlock(&memory->lock);
}

struct tee_shm *mitee_memory_get(struct mitee_shm_registry *memory, u64 cookie, bool dynamic)
{
	struct mitee_memory *entry;
	struct tee_shm *shm = ERR_PTR(-EINVAL);

	if ((!dynamic && !cookie) || (dynamic && cookie == U64_MAX))
		return NULL;
	mutex_lock(&memory->lock);
	if (!memory->closed) {
		list_for_each_entry(entry, &memory->entries, link) {
			if (entry->retired || entry->dynamic != dynamic ||
			    cookie != (dynamic ? entry->handle : (unsigned long)entry->shm))
				continue;
			/* Removal runs with this mutex after the TEE last reference drops. */
			if (refcount_inc_not_zero(&entry->shm->refcount))
				shm = entry->shm;
			break;
		}
	}
	mutex_unlock(&memory->lock);
	return shm;
}

/* Transfer one allocation reference to the peer, without accepting arbitrary
 * live client buffers as RPC allocations. The pool tracker owns the entry;
 * rpc_owned owns the reference until a matching SHM_FREE takes it once.
 */
int mitee_memory_rpc_add(struct mitee_shm_registry *memory, struct tee_shm *shm, u32 type)
{
	struct mitee_memory *entry;
	int ret = -EINVAL;

	mutex_lock(&memory->lock);
	if (!memory->closed) {
		list_for_each_entry(entry, &memory->entries, link) {
			if (entry->dynamic || entry->retired || entry->shm != shm)
				continue;
			if (!entry->rpc_owned) {
				entry->rpc_type = type;
				entry->rpc_owned = true;
				ret = 0;
			}
			break;
		}
	}
	mutex_unlock(&memory->lock);
	return ret;
}

struct tee_shm *mitee_memory_rpc_take(struct mitee_shm_registry *memory, u64 cookie, u32 type)
{
	struct mitee_memory *entry;
	struct tee_shm *shm = ERR_PTR(-EINVAL);

	if (!cookie)
		return shm;
	mutex_lock(&memory->lock);
	if (!memory->closed) {
		list_for_each_entry(entry, &memory->entries, link) {
			if (entry->dynamic || entry->retired || !entry->rpc_owned ||
			    entry->rpc_type != type || cookie != (unsigned long)entry->shm)
				continue;
			entry->rpc_owned = false;
			shm = entry->shm;
			break;
		}
	}
	mutex_unlock(&memory->lock);
	/* Transfer the allocation reference, not a second lookup reference. The
	 * caller puts it outside memory.lock, since pool free untracks the entry.
	 */
	return shm;
}

static int mitee_memory_reclaim(struct mitee_shm_registry *memory, struct mitee_memory *entry)
{
	union mitee_shm_arg storage = {};
	struct optee_msg_arg *arg = (void *)storage.bytes;
	u32 sources[2] = { entry->self, entry->peer };
	int dest = entry->self, perm = PERM_READ | PERM_WRITE | PERM_EXEC;
	int ret;

	/* secure_buffer documents EADDRNOTAVAIL as indeterminate ownership. */
	if (entry->uncertain)
		return -EADDRNOTAVAIL;
	if (entry->notify) {
		arg->cmd = OPTEE_MSG_CMD_UNREGISTER_SHM;
		arg->num_params = 1;
		arg->params[0].attr = OPTEE_MSG_ATTR_TYPE_RMEM_INPUT;
		arg->params[0].u.rmem.shm_ref = entry->handle;
		ret = mitee_tee_call(memory->tee, arg, sizeof(storage));
		if (ret)
			return ret;
		/* Stock does not gate RM reclaim on this notification's GP status.
		 * RM reclaim and hyp_assign still decide whether backing may be freed.
		 */
		if (arg->ret)
			dev_warn(memory->tee->dev,
				 "SHM unregister GP status %#x origin %u; checking RM reclaim\n",
				 arg->ret, arg->ret_origin);
		entry->notify = false;
	}
	if (entry->shared) {
		ret = ghd_rm_mem_reclaim(entry->handle, 0);
		if (ret)
			return ret;
		entry->shared = false;
	}
	if (entry->assigned) {
		if (entry->lend)
			sources[0] = entry->peer;
		ret = hyp_assign_table(&entry->sgt, sources, entry->lend ? 1 : 2,
				       &dest, &perm, 1);
		if (ret)
			return ret;
		entry->assigned = false;
	}
	return 0;
}

static void mitee_memory_free(struct mitee_memory *entry)
{
	size_t n;

	if (entry->pages) {
		for (n = 0; n < entry->count; n++)
			put_page(entry->pages[n]);
		kfree(entry->pages);
		sg_free_table(&entry->sgt);
	}
	mitee_vm_backing_put(entry->owned_vm);
	kfree(entry);
}

/* Stock 0x6970: module 0, commands 0/1; value.c is size/parcel handle.
 * Allocation topology may differ from stock's order-9 descending allocator;
 * the SG descriptor and ownership protocol do not depend on that topology.
 */
u32 mitee_secure_memory_callback(void *data, struct optee_msg_param_value *value,
				 void *buffer, u32 size, u32 *size_out)
{
	struct mitee_tee *tee = data;
	struct mitee_shm_registry *memory = &tee->memory;
	struct mitee_memory *entry;
	struct gh_acl_desc *acl = NULL;
	struct gh_sgl_desc *sgl = NULL;
	struct scatterlist *sg;
	size_t bytes, n;
	u32 source, result = MITEE_RPC_BAD_PARAMETERS;
	int dest, perm = PERM_READ | PERM_WRITE | PERM_EXEC;
	int ret;

	if (!value || value->b || value->a > 1 || !READ_ONCE(tee->ready))
		return result;
	mutex_lock(&memory->lock);
	if (memory->closed)
		goto unlock;
	if (value->a == 1) {
		if (!value->c)
			goto unlock;
		list_for_each_entry(entry, &memory->entries, link) {
			if (!entry->lend || entry->handle != value->c)
				continue;
			ret = mitee_memory_reclaim(memory, entry);
			if (ret) {
				result = MITEE_COMMUNICATION;
			} else {
				list_del(&entry->link);
				mitee_memory_free(entry);
				result = MITEE_RPC_SUCCESS;
			}
			goto unlock;
		}
		goto unlock;
	}
	/* Bound allocation and rounding, rather than truncating peer u64 to u32. */
	if (!value->c || value->c > SZ_64M)
		goto unlock;
	bytes = PAGE_ALIGN(value->c);
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry) {
		result = MITEE_RPC_OUT_OF_MEMORY;
		goto unlock;
	}
	entry->pages = kcalloc(bytes / PAGE_SIZE, sizeof(*entry->pages), GFP_KERNEL);
	if (!entry->pages)
		goto free_entry;
	for (n = 0; n < bytes / PAGE_SIZE; n++) {
		entry->pages[n] = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!entry->pages[n])
			goto free_entry;
		entry->count++;
	}
	ret = sg_alloc_table_from_pages(&entry->sgt, entry->pages, entry->count,
					0, bytes, GFP_KERNEL);
	if (ret)
		goto free_entry;
	ret = ghd_rm_get_vmid(GH_PRIMARY_VM, &entry->self);
	if (!ret)
		ret = ghd_rm_get_vmid(tee->owner.control.peer_name, &entry->peer);
	if (ret)
		goto free_entry;
	acl = kzalloc(struct_size(acl, acl_entries, 1), GFP_KERNEL);
	sgl = kzalloc(struct_size(sgl, sgl_entries, entry->sgt.nents), GFP_KERNEL);
	if (!acl || !sgl)
		goto free_entry;
	acl->n_acl_entries = 1;
	acl->acl_entries[0].vmid = entry->peer;
	acl->acl_entries[0].perms = GH_RM_ACL_R | GH_RM_ACL_W | GH_RM_ACL_X;
	sgl->n_sgl_entries = entry->sgt.nents;
	for_each_sg(entry->sgt.sgl, sg, entry->sgt.nents, n) {
		sgl->sgl_entries[n].ipa_base = sg_phys(sg);
		sgl->sgl_entries[n].size = sg->length;
	}
	entry->lend = true;
	entry->dynamic = true;
	entry->retired = true; /* No TEE object/cookie lookup for peer-owned pages. */
	source = entry->self;
	dest = entry->peer;
	ret = hyp_assign_table(&entry->sgt, &source, 1, &dest, &perm, 1);
	if (ret) {
		result = MITEE_COMMUNICATION;
		if (ret == -EADDRNOTAVAIL) {
			entry->uncertain = true;
			list_add_tail(&entry->link, &memory->entries);
			entry = NULL;
		}
		goto free_entry;
	}
	entry->assigned = true;
	ret = ghd_rm_mem_lend(GH_RM_MEM_TYPE_NORMAL, 0, 0, acl, sgl, NULL, &entry->handle);
	if (ret) {
		result = MITEE_COMMUNICATION;
		if (mitee_memory_reclaim(memory, entry)) {
			list_add_tail(&entry->link, &memory->entries);
			entry = NULL; /* Failed restore retains the exclusively lent pages. */
		}
		goto free_entry;
	}
	entry->shared = true;
	list_add_tail(&entry->link, &memory->entries);
	value->a = entry->handle;
	value->b = value->c;
	result = MITEE_RPC_SUCCESS;
	entry = NULL;
free_entry:
	kfree(acl);
	kfree(sgl);
	if (entry) {
		mitee_memory_free(entry);
		if (result == MITEE_RPC_BAD_PARAMETERS)
			result = MITEE_RPC_OUT_OF_MEMORY;
	}
unlock:
	mutex_unlock(&memory->lock);
	return result;
}

/* Stock optee_check_mem_type (0x0c04): reject non-normal user mappings. */
static int mitee_memory_check_type(struct tee_shm *shm, unsigned long start, size_t bytes)
{
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;
	unsigned long end, cursor = start;
	int ret = -EINVAL;

	if (!(shm->flags & TEE_SHM_USER_MAPPED))
		/* vmalloc is accepted only with a matching owned allocation below. */
		return virt_addr_valid((void *)start) || is_vmalloc_addr((void *)start) ?
			0 : -EINVAL;
	if (!mm || check_add_overflow(start, bytes, &end))
		return -EINVAL;
	mmap_read_lock(mm);
	{
		VMA_ITERATOR(vmi, mm, start);

		for_each_vma_range(vmi, vma, end) {
			if (vma->vm_start > cursor ||
			    (pgprot_val(vma->vm_page_prot) & PTE_ATTRINDX_MASK) !=
			    PTE_ATTRINDX(MT_NORMAL))
				goto unlock;
			cursor = vma->vm_end;
		}
		if (cursor >= end)
			ret = 0;
	}
unlock:
	mmap_read_unlock(mm);
	return ret;
}

int mitee_memory_register(struct tee_context *ctx, struct tee_shm *shm,
			  struct page **pages, size_t count, unsigned long start)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_shm_registry *memory = &tee->memory;
	struct mitee_memory *entry;
	struct mitee_vm_backing *backing;
	struct gh_acl_desc *acl;
	struct gh_sgl_desc *sgl;
	struct scatterlist *sg;
	u32 source;
	int dest[2], perms[2] = { PERM_READ | PERM_WRITE, PERM_READ | PERM_WRITE };
	size_t bytes, n;
	int ret, rollback;

	/* Stock denies registration on the supplicant device; it uses pool SHM. */
	if (ctx->teedev == tee->supplicant)
		return -EACCES;
	if (!READ_ONCE(tee->ready) || !count || !pages ||
	    count > UINT_MAX || check_mul_overflow(count, (size_t)PAGE_SIZE, &bytes) ||
	    shm->offset >= PAGE_SIZE || shm->size > bytes - shm->offset)
		return -EINVAL;
	ret = mitee_memory_check_type(shm, start, bytes);
	if (ret)
		return ret;
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return -ENOMEM;
	entry->pages = kmemdup(pages, count * sizeof(*pages), GFP_KERNEL);
	if (!entry->pages) {
		ret = -ENOMEM;
		goto free_entry;
	}
	for (n = 0; n < count; n++)
		get_page(pages[n]);
	entry->count = count;
	ret = sg_alloc_table_from_pages(&entry->sgt, pages, count, 0, bytes, GFP_KERNEL);
	if (ret)
		goto put_pages;
	ret = ghd_rm_get_vmid(GH_PRIMARY_VM, &entry->self);
	if (!ret)
		ret = ghd_rm_get_vmid(tee->owner.control.peer_name, &entry->peer);
	if (ret)
		goto free_sgt;
	acl = kzalloc(struct_size(acl, acl_entries, 2), GFP_KERNEL);
	sgl = kzalloc(struct_size(sgl, sgl_entries, entry->sgt.nents), GFP_KERNEL);
	if (!acl || !sgl) {
		ret = -ENOMEM;
		goto free_desc;
	}
	acl->n_acl_entries = 2;
	acl->acl_entries[0].vmid = entry->self;
	acl->acl_entries[1].vmid = entry->peer;
	acl->acl_entries[0].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	acl->acl_entries[1].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	sgl->n_sgl_entries = entry->sgt.nents;
	for_each_sg(entry->sgt.sgl, sg, entry->sgt.nents, n) {
		sgl->sgl_entries[n].ipa_base = sg_phys(sg);
		sgl->sgl_entries[n].size = sg->length;
	}
	source = entry->self;
	dest[0] = entry->self;
	dest[1] = entry->peer;
	mutex_lock(&memory->lock);
	if (memory->closed || !READ_ONCE(tee->ready)) {
		ret = -ESHUTDOWN;
		goto unlock;
	}
	if (!(shm->flags & TEE_SHM_USER_MAPPED) && is_vmalloc_addr((void *)start)) {
		list_for_each_entry(backing, &memory->pending_vm, pending) {
			if (backing->ctx == ctx && backing->addr == (void *)start &&
			    backing->size == shm->size && shm->kaddr == backing->addr) {
				backing->claimed = true;
				refcount_inc(&backing->refs);
				entry->owned_vm = backing;
				list_del(&backing->pending);
				break;
			}
		}
		if (!entry->owned_vm) {
			ret = -EINVAL;
			goto unlock;
		}
	}
	ret = hyp_assign_table(&entry->sgt, &source, 1, dest, perms, 2);
	if (ret) {
		if (ret == -EADDRNOTAVAIL) {
			entry->dynamic = true;
			entry->retired = true;
			entry->uncertain = true;
			list_add_tail(&entry->link, &memory->entries);
			entry = NULL;
		}
		goto unlock;
	}
	entry->assigned = true;
	ret = ghd_rm_mem_share(GH_RM_MEM_TYPE_NORMAL, 0, 0, acl, sgl, NULL, &entry->handle);
	if (!ret) {
		entry->shared = true;
		entry->notify = true;
		entry->shm = shm;
		entry->dynamic = true;
		shm->sec_world_id = entry->handle;
		list_add_tail(&entry->link, &memory->entries);
	} else {
		rollback = mitee_memory_reclaim(memory, entry);
		if (rollback) {
			/* Independent page refs survive the generic TEE registration unwind. */
			entry->retired = true;
			entry->dynamic = true;
			list_add_tail(&entry->link, &memory->entries);
			entry = NULL;
		}
	}
unlock:
	mutex_unlock(&memory->lock);
free_desc:
	kfree(acl);
	kfree(sgl);
	if (!ret || !entry)
		return ret;
free_sgt:
	sg_free_table(&entry->sgt);
put_pages:
	for (n = 0; n < entry->count; n++)
		put_page(entry->pages[n]);
	kfree(entry->pages);
free_entry:
	mitee_vm_backing_put(entry->owned_vm);
	kfree(entry);
	return ret;
}

/* Never run a yielding unregister on an RPC worker or under registry.lock. */
static void mitee_memory_reclaim_work(struct work_struct *work)
{
	struct mitee_memory *entry = container_of(work, struct mitee_memory, reclaim_work);
	struct mitee_shm_registry *memory = entry->registry;
	int ret = mitee_memory_reclaim(memory, entry);

	mutex_lock(&memory->lock);
	if (!ret)
		list_del(&entry->link);
	mutex_unlock(&memory->lock);
	if (!ret)
		mitee_memory_free(entry);
	else
		dev_err(memory->tee->dev, "SHM reclaim failed: %d; page references retained\n",
			ret);
}

int mitee_memory_unregister(struct tee_context *ctx, struct tee_shm *shm)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_shm_registry *memory = &tee->memory;
	struct mitee_memory *entry;
	int ret = -ENOENT;

	mutex_lock(&memory->lock);
	list_for_each_entry(entry, &memory->entries, link) {
		if (!entry->dynamic || entry->retired || entry->shm != shm)
			continue;
		entry->retired = true;
		/* TEE releases its own page pins after this callback returns. */
		entry->shm = NULL;
		entry->registry = memory;
		INIT_WORK(&entry->reclaim_work, mitee_memory_reclaim_work);
		queue_work(memory->reclaim_wq, &entry->reclaim_work);
		ret = 0;
		break;
	}
	mutex_unlock(&memory->lock);
	return ret;
}

/* After TEE devices and RPC workers drain. Errors require retaining the context. */
int mitee_memory_close(struct mitee_shm_registry *memory)
{
	int ret;

	mutex_lock(&memory->lock);
	memory->closed = true;
	mutex_unlock(&memory->lock);
	flush_workqueue(memory->reclaim_wq);
	mutex_lock(&memory->lock);
	ret = list_empty(&memory->entries) && list_empty(&memory->pending_vm) ? 0 : -EBUSY;
	mutex_unlock(&memory->lock);
	destroy_workqueue(memory->reclaim_wq);
	memory->reclaim_wq = NULL;
	return ret;
}

static int mitee_buffer_resolve(void *data, u64 cookie, u64 pa, u64 size, u64 attr,
				struct mitee_rpc_span *span)
{
	struct mitee_tee *tee = data;
	struct tee_shm *shm = mitee_memory_get(&tee->memory, cookie, false);
	u64 offset;

	if (IS_ERR_OR_NULL(shm))
		return -EINVAL;
	if (pa < shm->paddr)
		goto bad;
	offset = pa - shm->paddr;
	if (offset > shm->size || size > shm->size - offset)
		goto bad;
	span->buffer = tee_shm_get_va(shm, offset);
	if (IS_ERR(span->buffer))
		goto bad;
	span->capacity = size;
	span->pin = shm;
	return 0;
bad:
	tee_shm_put(shm);
	return -EINVAL;
}

static void mitee_buffer_release(void *data, struct mitee_rpc_span *span)
{
	tee_shm_put(span->pin);
	memset(span, 0, sizeof(*span));
}

const struct mitee_rpc_buffer_ops mitee_tee_buffer_ops = {
	.resolve = mitee_buffer_resolve,
	.release = mitee_buffer_release,
};
