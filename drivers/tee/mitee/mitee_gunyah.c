// SPDX-License-Identifier: GPL-2.0-only
/* Recovered from stock haotian mitee_dlkm .text 0x6c30 and 0x6b78. */
#include <linux/bitops.h>
#include <linux/errno.h>
#include <linux/overflow.h>
#include <linux/slab.h>
#include "mitee_gunyah.h"

static bool mitee_memparcel_valid(const struct mitee_memparcel *parcel)
{
	phys_addr_t end;

	return parcel && parcel->size &&
		parcel->self_vmid < 64 && parcel->peer_vmid < 64 &&
		parcel->self_vmid != parcel->peer_vmid &&
		!check_add_overflow(parcel->pa, (phys_addr_t)parcel->size - 1,
				    &end);
}

static int mitee_memparcel_restore(struct mitee_memparcel *parcel)
{
	const struct qcom_scm_vmperm self = {
		.vmid = parcel->self_vmid,
		.perm = QCOM_SCM_PERM_RWX,
	};
	u64 owners = BIT_ULL(parcel->self_vmid) | BIT_ULL(parcel->peer_vmid);
	int ret;

	ret = qcom_scm_assign_mem(parcel->pa, parcel->size, &owners, &self, 1);
	if (!ret)
		parcel->assigned = false;
	return ret;
}

int mitee_msgq_share_mem_contiguous(struct mitee_memparcel *parcel)
{
	struct gh_acl_desc *acl;
	struct gh_sgl_desc *sgl;
	struct qcom_scm_vmperm dest[2];
	u64 owners;
	int ret, rollback;

	if (!mitee_memparcel_valid(parcel))
		return -EINVAL;
	if (parcel->assigned || parcel->shared)
		return -EBUSY;

	/* Allocate before assigning ownership: stock leaks grants on ENOMEM. */
	acl = kzalloc(struct_size(acl, acl_entries, 2), GFP_KERNEL);
	if (!acl)
		return -ENOMEM;
	sgl = kzalloc(struct_size(sgl, sgl_entries, 1), GFP_KERNEL);
	if (!sgl) {
		kfree(acl);
		return -ENOMEM;
	}
	acl->n_acl_entries = 2;
	acl->acl_entries[0].vmid = parcel->self_vmid;
	acl->acl_entries[0].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	acl->acl_entries[1].vmid = parcel->peer_vmid;
	acl->acl_entries[1].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	sgl->n_sgl_entries = 1;
	sgl->sgl_entries[0].ipa_base = parcel->pa;
	sgl->sgl_entries[0].size = parcel->size;
	dest[0].vmid = parcel->self_vmid;
	dest[0].perm = QCOM_SCM_PERM_RW;
	dest[1].vmid = parcel->peer_vmid;
	dest[1].perm = QCOM_SCM_PERM_RW;
	owners = BIT_ULL(parcel->self_vmid);
	ret = qcom_scm_assign_mem(parcel->pa, parcel->size, &owners, dest, 2);
	if (ret)
		goto out;
	parcel->assigned = true;

	ret = ghd_rm_mem_share(GH_RM_MEM_TYPE_NORMAL, 0, parcel->label,
			      acl, sgl, NULL, &parcel->handle);
	if (!ret) {
		parcel->shared = true;
	} else {
		/* Preserve assigned state if rollback fails, for explicit retry. */
		rollback = mitee_memparcel_restore(parcel);
		if (rollback)
			ret = rollback;
	}
out:
	kfree(sgl);
	kfree(acl);
	return ret;
}

int mitee_msgq_unshare_mem_contiguous(struct mitee_memparcel *parcel)
{
	int ret;

	if (!mitee_memparcel_valid(parcel))
		return -EINVAL;
	if (parcel->shared) {
		ret = ghd_rm_mem_reclaim(parcel->handle, 0);
		/* Never revoke SCM ownership while Gunyah still owns the parcel. */
		if (ret)
			return ret;
		parcel->shared = false;
		parcel->handle = 0;
	}
	if (parcel->assigned)
		return mitee_memparcel_restore(parcel);
	return 0;
}
