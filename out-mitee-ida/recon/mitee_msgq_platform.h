/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_PLATFORM_H
#define _MITEE_MSGQ_PLATFORM_H
#include <linux/of.h>
#include <linux/types.h>
#include "mitee_msgq_control.h"

struct mitee_msgq_platform_config {
	u64 base;
	u64 size;
	u32 label;
	enum gh_vm_names peer_name;
};

int mitee_msgq_platform_parse(struct device_node *np,
			      struct mitee_msgq_platform_config *cfg);
int mitee_msgq_share_mem_contiguous(struct mitee_memparcel *mem);
int mitee_msgq_unshare_mem_contiguous(struct mitee_memparcel *mem);
int mitee_memparcel_restore(struct mitee_memparcel *mem);

#endif
