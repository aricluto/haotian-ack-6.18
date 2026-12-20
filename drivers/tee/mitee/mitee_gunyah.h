/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_GUNYAH_H
#define _MITEE_GUNYAH_H

#include <linux/gunyah/gh_rm_drv.h>

/* Private recovery state, not the stock driver's opaque context layout. */
struct mitee_memparcel {
	phys_addr_t pa;
	size_t size;
	gh_vmid_t self_vmid;
	gh_vmid_t peer_vmid;
	gh_label_t label;
	gh_memparcel_handle_t handle;
	bool assigned;
	bool shared;
};

/* Callers must zero-initialize state and serialize share/unshare operations. */
int mitee_msgq_share_mem_contiguous(struct mitee_memparcel *parcel);
int mitee_msgq_unshare_mem_contiguous(struct mitee_memparcel *parcel);
#endif
