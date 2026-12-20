// SPDX-License-Identifier: GPL-2.0-only
/* Stock probe .text 0x5f38..0x6054 and haotian mitee-hlos-ipc binding. */
#include <linux/errno.h>
#include <linux/mm.h>
#include <linux/of_address.h>
#include <linux/overflow.h>
#include "mitee_msgq_platform.h"

int mitee_msgq_platform_parse(struct device_node *node,
			      struct mitee_msgq_platform_config *config)
{
	struct mitee_msgq_platform_config parsed = { 0 };
	struct device_node *backing;
	struct resource resource;
	u32 peer;
	u64 end;
	int ret;

	if (!node || !config || !of_device_is_compatible(node, "xiaomi,mitee-hlos-ipc"))
		return -EINVAL;
	if (!of_property_read_bool(node, "xiaomi,master"))
		return -EOPNOTSUPP;
	ret = of_property_read_u32(node, "gunyah-shm-label", &parsed.label);
	if (ret)
		return ret;
	ret = of_property_read_u32(node, "peer-name", &peer);
	if (ret)
		return ret;
	if (peer <= GH_PRIMARY_VM || peer >= GH_VM_MAX)
		return -EINVAL;
	parsed.peer = peer;
	backing = of_parse_phandle(node, "shared-buffer", 0);
	if (!backing)
		return -EINVAL;
	if (!of_property_read_bool(backing, "no-map")) {
		ret = -EOPNOTSUPP;
		goto put;
	}
	ret = of_address_to_resource(backing, 0, &resource);
	if (ret)
		goto put;
	parsed.pa = resource.start;
	parsed.size = resource_size(&resource);
	if (!parsed.pa || !IS_ALIGNED(parsed.pa, PAGE_SIZE) ||
	    !IS_ALIGNED(parsed.size, PAGE_SIZE) ||
	    parsed.size < MITEE_MSGQ_STATIC_SIZE ||
	    check_add_overflow(parsed.pa, parsed.size - 1, &end)) {
		ret = -EINVAL;
		goto put;
	}
	*config = parsed;
put:
	of_node_put(backing);
	return ret;
}
