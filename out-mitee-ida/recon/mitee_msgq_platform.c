// SPDX-License-Identifier: GPL-2.0-only
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include "mitee_msgq_platform.h"

struct qcom_scm_vmperm {
	u32 vmid;
	u32 perm;
};

extern int qcom_scm_assign_mem(phys_addr_t mem_addr, size_t mem_sz, u64 *src,
			       const struct qcom_scm_vmperm *newvm,
			       unsigned int dest_cnt);
extern int ghd_rm_mem_share(u8 mem_type, u8 flags, u32 label,
			    void *acl_desc, void *sgl_desc, void *mem_attr_desc,
			    u32 *handle);
extern int ghd_rm_mem_reclaim(u32 handle, u8 flags);

int mitee_msgq_platform_parse(struct device_node *np,
			      struct mitee_msgq_platform_config *cfg)
{
	struct of_phandle_args args = {};
	struct resource res;
	u32 label = 0;
	u32 peer = 0;
	int ret;

	if (!np || !cfg)
		return -EINVAL;
	if (!of_device_is_compatible(np, "xiaomi,mitee-hlos-ipc"))
		return -EINVAL;
	if (!of_find_property(np, "xiaomi,master", NULL))
		return -EOPNOTSUPP;
	ret = of_property_read_variable_u32_array(np, "gunyah-shm-label", &label, 1, 0);
	if (ret < 0)
		return ret;
	ret = of_property_read_variable_u32_array(np, "peer-name", &peer, 1, 0);
	if (ret < 0)
		return ret;
	if (peer < GH_TRUSTED_VM || peer > GH_OEM_VM)
		return -EINVAL;
	ret = of_parse_phandle_with_args(np, "shared-buffer", NULL, 0, &args);
	if (ret)
		return -EINVAL;
	if (!args.np)
		return -EINVAL;
	if (!of_property_read_bool(args.np, "no-map")) {
		of_node_put(args.np);
		return -EOPNOTSUPP;
	}
	ret = of_address_to_resource(args.np, 0, &res);
	of_node_put(args.np);
	if (ret)
		return ret;
	if (!res.start || res.end < res.start ||
	    !IS_ALIGNED(res.start, SZ_4K) ||
	    !IS_ALIGNED(resource_size(&res), SZ_4K) ||
	    resource_size(&res) < SZ_2M)
		return -EINVAL;
	cfg->base = res.start;
	cfg->size = resource_size(&res);
	cfg->label = label;
	cfg->peer_name = peer;
	return 0;
}

int mitee_memparcel_restore(struct mitee_memparcel *mem)
{
	struct qcom_scm_vmperm perm = { 0 };
	u64 src;
	int ret;

	if (!mem || mem->self_vmid > 63 || mem->peer_vmid > 63)
		return -EINVAL;
	src = (1ULL << mem->self_vmid) | (1ULL << mem->peer_vmid);
	perm.vmid = mem->self_vmid;
	perm.perm = 7;
	ret = qcom_scm_assign_mem(mem->base, mem->size, &src, &perm, 1);
	if (!ret)
		mem->assigned = false;
	return ret;
}

int mitee_msgq_share_mem_contiguous(struct mitee_memparcel *mem)
{
	u8 *acl;
	u8 *sgl;
	u64 src;
	struct qcom_scm_vmperm perms[2];
	int ret;

	if (!mem || !mem->size || mem->self_vmid > 63 ||
	    mem->peer_vmid > 63 || mem->self_vmid == mem->peer_vmid ||
	    mem->base + mem->size - 1 < mem->base)
		return -EINVAL;
	if (mem->assigned || mem->shared)
		return -EBUSY;
	acl = kzalloc(12, GFP_KERNEL);
	if (!acl)
		return -ENOMEM;
	sgl = kzalloc(24, GFP_KERNEL);
	if (!sgl) {
		kfree(acl);
		return -ENOMEM;
	}
	put_unaligned_le32(2, acl + 0);
	put_unaligned_le16(mem->self_vmid, acl + 4);
	acl[6] = 6;
	put_unaligned_le16(mem->peer_vmid, acl + 8);
	acl[10] = 6;
	put_unaligned_le32(1, sgl + 0);
	put_unaligned_le64(mem->base, sgl + 6);
	put_unaligned_le64(mem->size, sgl + 14);
	src = 1ULL << mem->self_vmid;
	perms[0].vmid = mem->self_vmid;
	perms[0].perm = 6;
	perms[1].vmid = mem->peer_vmid;
	perms[1].perm = 6;
	ret = qcom_scm_assign_mem(mem->base, mem->size, &src, perms, 2);
	if (!ret) {
		mem->assigned = true;
		ret = ghd_rm_mem_share(0, 0, mem->persistent_ram_zone, acl, sgl,
				       NULL, &mem->handle);
		if (ret) {
			int share_ret = ret;
			ret = mitee_memparcel_restore(mem);
			if (ret)
				pr_err("mitee: ghd_rm_mem_share failed (%d) and restore failed (%d)\n",
				       share_ret, ret);
			else
				ret = share_ret;
		} else {
			mem->shared = true;
		}
	}
	kfree(sgl);
	kfree(acl);
	return ret;
}

int mitee_msgq_unshare_mem_contiguous(struct mitee_memparcel *mem)
{
	u64 src;
	struct qcom_scm_vmperm perm = {};
	int ret;

	if (!mem || !mem->size || mem->self_vmid > 63 ||
	    mem->peer_vmid > 63 || mem->self_vmid == mem->peer_vmid ||
	    mem->base + mem->size - 1 < mem->base)
		return -EINVAL;
	if (mem->shared) {
		ret = ghd_rm_mem_reclaim(mem->handle, 0);
		if (ret)
			return ret;
		mem->shared = false;
		mem->handle = 0;
	}
	if (mem->assigned) {
		src = (1ULL << mem->self_vmid) | (1ULL << mem->peer_vmid);
		perm.vmid = mem->self_vmid;
		perm.perm = 7;
		ret = qcom_scm_assign_mem(mem->base, mem->size, &src, &perm, 1);
		if (ret)
			return ret;
		mem->assigned = false;
	}
	return 0;
}

