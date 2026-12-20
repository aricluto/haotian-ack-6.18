/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_NOTIFIER_H
#define _MITEE_MSGQ_NOTIFIER_H

#include <linux/notifier.h>
#include "mitee_msgq_control.h"

struct mitee_msgq_notifier {
	struct notifier_block block;
	struct mitee_msgq_control *control;
	bool registered;
	int last_error;
};

/* Zero-initialize; serialize start/stop and retain context until stop succeeds. */
int mitee_msgq_notifier_start(struct mitee_msgq_notifier *notifier,
			      struct mitee_msgq_control *control);
/* Cancels IO before SRCU unregister; owner still joins/drains and reclaims. */
int mitee_msgq_notifier_stop(struct mitee_msgq_notifier *notifier);
#endif
