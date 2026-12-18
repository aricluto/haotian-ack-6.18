/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * haotian 6.18 vendor compat: QMP packet format used by the SM8750
 * Adreno GMU AOP mailbox client.
 */
#ifndef _QMP_H_
#define _QMP_H_

#include <linux/types.h>

struct qmp_pkt {
	u32 size;
	void *data;
};

#endif /* _QMP_H_ */
