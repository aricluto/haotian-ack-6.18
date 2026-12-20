/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_CALL_H
#define _MITEE_CALL_H
#include <linux/types.h>

/* BTF: union mitee_call_args, size 40, single u64 keys[5] member */
union mitee_call_args {
	u64 keys[5];
};

typedef int (*mitee_call_fn)(union mitee_call_args *args);

#endif
