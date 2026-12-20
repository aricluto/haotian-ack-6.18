#ifndef _HOSTTEST_PROBE_OF_H
#define _HOSTTEST_PROBE_OF_H

#include <linux/types.h>

struct device_node {
	int dummy;
};

struct property {
	const char *name;
};

struct of_device_id {
	char name[32];
	char type[32];
	char compatible[128];
	const void *data;
};

struct device_node *of_get_parent(const struct device_node *node);
struct device_node *of_get_next_available_child(const struct device_node *parent,
						struct device_node *prev);
int of_device_is_compatible(const struct device_node *device,
			    const char *compat);
struct property *of_find_property(const struct device_node *np,
				  const char *name, int *lenp);
int of_property_count_elems_of_size(const struct device_node *np,
				    const char *propname, int elem_size);
int of_property_read_u32_index(const struct device_node *np,
			       const char *propname, u32 index,
			       u32 *out_value);

#endif
