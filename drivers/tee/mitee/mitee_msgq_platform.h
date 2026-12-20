/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_PLATFORM_H
#define _MITEE_MSGQ_PLATFORM_H

#include <linux/of.h>
#include "mitee_msgq_control.h"

#define MITEE_MSGQ_CHANNEL_LABEL 5

struct mitee_msgq_platform_config {
	u64 pa;
	u64 size;
	gh_label_t label;
	enum gh_vm_names peer;
};

/* Haotian master + reserved no-map backing; DMA fallback is not recovered. */
int mitee_msgq_platform_parse(struct device_node *node,
			      struct mitee_msgq_platform_config *config);
#endif
