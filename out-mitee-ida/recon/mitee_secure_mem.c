// SPDX-License-Identifier: GPL-2.0-only
/*
 * Secure-memory RPC callback (module 0, ops 0 and 1).
 *
 * Reconstructed from stock mitee_secure_memory_callback at 0xf428.  The
 * callback consumes optee_msg_param_value fields directly:
 *   op 0 (value->a == 0, value->b == 0, value->c = byte size [1..64 MiB]):
 *        allocate pages, lend them to the peer VM, return handle in
 *        value->a and the original size in value->b.
 *   op 1 (value->a == 1, value->c = handle):
 *        reclaim and free a page set previously created by op 0.
 * The buffer/size/out arguments are part of the RPC callback ABI and are
 * unused by this handler in the stock code.
 */
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/scatterlist.h>
#include <linux/types.h>
#include "mitee_params.h"
#include "mitee_memory.h"
#include "mitee_tee.h"

#define MITEE_SEC_MEM_ERR_INVALID	0xFFFF0006U
#define MITEE_SEC_MEM_ERR_NOMEM		0xFFFF000CU
#define MITEE_SEC_MEM_ERR_OPERATION	0xFFFF000EU

#define MITEE_SEC_MEM_MAX_SIZE		0x4000000ULL

extern int ghd_rm_get_vmid(u32 vm_name, u16 *vmid);
extern int ghd_rm_mem_reclaim(u32 handle, u8 flags);
extern int ghd_rm_mem_lend(u8 mem_type, u8 flags, u32 label,
			   void *acl_desc, void *sgl_desc,
			   void *mem_attr_desc, u32 *handle);
extern int hyp_assign_table(struct sg_table *table, u32 *source_vm_list,
			    int source_nelems, int *dest_vmids, int *dest_perms,
			    int dest_nelems);

u32 mitee_secure_memory_callback(void *data,
				 struct optee_msg_param_value *value,
				 void *buffer, u32 size, void *out);

/*
 * Gunyah RM wire descriptors.  These are the same packed layouts used by
 * mitee_memory_register and by gh_rm_drv.h, kept local so the module does
 * not depend on the Gunyah headers being exposed to this build.
 */
struct mitee_secure_acl_entry {
	u16 vmid;
	u8 perms;
	u8 reserved;
} __packed;

struct mitee_secure_acl_desc {
	u32 n_acl_entries;
	struct mitee_secure_acl_entry acl_entries[];
} __packed;

struct mitee_secure_sgl_entry {
	u64 ipa_base;
	u64 size;
} __packed;

struct mitee_secure_sgl_desc {
	u32 n_sgl_entries;
	u16 reserved;
	struct mitee_secure_sgl_entry sgl_entries[];
};

static __always_inline u32 mitee_secure_memory_alloc(struct mitee_tee *tee,
				     struct optee_msg_param_value *value)
{
	struct mitee_memory *mem;
	struct mitee_secure_acl_desc *acl = NULL;
	struct mitee_secure_sgl_desc *sgl = NULL;
	struct scatterlist *sg;
	struct page *page;
	u64 old_size = value->c;
	unsigned long page_count;
	size_t i, nents;
	u32 self_vmid;
	int peer_vmid;
	int dest_perm = 7;
	int ret;

	if (!old_size || old_size > MITEE_SEC_MEM_MAX_SIZE)
		return MITEE_SEC_MEM_ERR_INVALID;

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	if (!mem)
		return MITEE_SEC_MEM_ERR_NOMEM;

	page_count = (old_size + PAGE_SIZE - 1) >> PAGE_SHIFT;
	mem->pages = kzalloc(page_count * sizeof(*mem->pages), GFP_KERNEL);
	if (!mem->pages) {
		ret = MITEE_SEC_MEM_ERR_NOMEM;
		goto err_free_mem;
	}

	for (i = 0; i < page_count; i++) {
		page = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!page) {
			ret = MITEE_SEC_MEM_ERR_NOMEM;
			goto err_free_mem;
		}
		mem->pages[i] = page;
		mem->count++;
	}

	ret = sg_alloc_table_from_pages_segment(&mem->sg, mem->pages,
						(unsigned int)page_count, 0,
						(unsigned long)page_count << PAGE_SHIFT,
						UINT_MAX, GFP_KERNEL);
	if (ret) {
		ret = MITEE_SEC_MEM_ERR_NOMEM;
		goto err_free_mem;
	}

	ret = ghd_rm_get_vmid(GH_PRIMARY_VM, &mem->self_vmid);
	if (ret) {
		ret = MITEE_SEC_MEM_ERR_NOMEM;
		goto err_free_mem;
	}
	ret = ghd_rm_get_vmid(tee->owner.control.peer_name, &mem->peer_vmid);
	if (ret) {
		ret = MITEE_SEC_MEM_ERR_NOMEM;
		goto err_free_mem;
	}

	acl = kzalloc(sizeof(*acl) + sizeof(acl->acl_entries[0]), GFP_KERNEL);
	nents = mem->sg.nents;
	sgl = kzalloc(sizeof(*sgl) + nents * sizeof(sgl->sgl_entries[0]),
		      GFP_KERNEL);
	if (!acl || !sgl) {
		ret = MITEE_SEC_MEM_ERR_NOMEM;
		goto err_free_acl_sgl;
	}

	acl->n_acl_entries = 1;
	acl->acl_entries[0].vmid = mem->peer_vmid;
	acl->acl_entries[0].perms = 7;

	sgl->n_sgl_entries = (u32)nents;
	sg = mem->sg.sgl;
	for (i = 0; i < nents; i++, sg = sg_next(sg)) {
		sgl->sgl_entries[i].ipa_base = sg_phys(sg);
		sgl->sgl_entries[i].size = sg->length;
	}

	/*
	 * The stock path marks the entry release_folio/registered/retired
	 * before the hypervisor assign, so a failed assign unwinds from the
	 * peer-only source set just like a normal release.
	 */
	mem->release_folio = true;
	mem->registered = true;
	mem->retired = true;

	self_vmid = mem->self_vmid;
	peer_vmid = mem->peer_vmid;
	ret = hyp_assign_table(&mem->sg, &self_vmid, 1, &peer_vmid,
			       &dest_perm, 1);
	if (ret) {
		if (ret == -99) {
			mem->uncertain = true;
			list_add_tail(&mem->link, &tee->memory.entries);
			mem = NULL;
		}
		ret = MITEE_SEC_MEM_ERR_OPERATION;
		goto err_free_acl_sgl;
	}

	mem->assigned = true;
	ret = ghd_rm_mem_lend(0, 0, 0, acl, sgl, NULL, &mem->handle);
	if (!ret) {
		mem->shared = true;
		list_add_tail(&mem->link, &tee->memory.entries);
		value->a = mem->handle;
		value->b = old_size;
		kfree(acl);
		kfree(sgl);
		return 0;
	}

	if (mitee_memory_reclaim(&tee->memory, mem) != 0) {
		list_add_tail(&mem->link, &tee->memory.entries);
		mem = NULL;
	}
	ret = MITEE_SEC_MEM_ERR_OPERATION;

err_free_acl_sgl:
	kfree(acl);
	kfree(sgl);
err_free_mem:
	if (mem)
		mitee_memory_free(mem);
	return ret;
}

static __always_inline u32 mitee_secure_memory_release(struct mitee_tee *tee,
				       struct optee_msg_param_value *value)
{
	struct mitee_memory *mem;

	if (!value->c)
		return MITEE_SEC_MEM_ERR_INVALID;

	list_for_each_entry(mem, &tee->memory.entries, link) {
		if (!mem->release_folio || value->c != mem->handle)
			continue;
		if (mitee_memory_reclaim(&tee->memory, mem) != 0)
			return MITEE_SEC_MEM_ERR_OPERATION;
		list_del(&mem->link);
		mitee_memory_free(mem);
		return 0;
	}
	return MITEE_SEC_MEM_ERR_INVALID;
}

u32 mitee_secure_memory_callback(void *data,
				 struct optee_msg_param_value *value,
				 void *buffer, u32 size, void *out)
{
	struct mitee_tee *tee = data;
	u32 ret;

	(void)buffer;
	(void)size;
	(void)out;

	if (!value || value->b || value->a > 1 || !tee->published)
		return MITEE_SEC_MEM_ERR_INVALID;

	mutex_lock(&tee->memory.lock);
	if (tee->memory.closed) {
		ret = MITEE_SEC_MEM_ERR_INVALID;
	} else if (value->a == 1) {
		ret = mitee_secure_memory_release(tee, value);
	} else {
		ret = mitee_secure_memory_alloc(tee, value);
	}
	mutex_unlock(&tee->memory.lock);
	return ret;
}

