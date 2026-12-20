/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_RECEIVER_H
#define _MITEE_MSGQ_RECEIVER_H

#include <linux/kthread.h>
#include "mitee_msgq_control.h"

struct mitee_msgq_receiver {
	struct mitee_msgq_control *control;
	struct task_struct *task;
	wait_queue_head_t retry_wait;
	bool stop_requested;
	int last_error;
};

int mitee_msgq_receiver_dispatch(struct mitee_msgq_control *control,
				const void *buffer, size_t size);
/* Owner zero-initializes the receiver and serializes start/stop calls. */
int mitee_msgq_receiver_start(struct mitee_msgq_receiver *receiver,
			     struct mitee_msgq_control *control);
/* Joins receive task; does not drain other callers, unregister or reclaim. */
int mitee_msgq_receiver_stop(struct mitee_msgq_receiver *receiver);
#endif
