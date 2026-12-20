/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_RECEIVER_H
#define _MITEE_MSGQ_RECEIVER_H
#include <linux/kthread.h>
#include <linux/notifier.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_msgq_control.h"

struct mitee_msgq_receiver {
	struct mitee_msgq_control *control;
	struct task_struct *task;
	wait_queue_head_t retry_wait;
	bool stop_requested;
	int last_error;
};

struct mitee_msgq_notifier {
	struct notifier_block block;
	struct mitee_msgq_control *control;
	bool registered;
	int last_error;
};

struct gh_rm_notif_vm_status_payload {
	u16 vmid;
	u16 reserved;
	u8 vm_status;
	u8 os_status;
	u16 app_status;
} __packed;

int mitee_msgq_receiver_dispatch(struct mitee_msgq_control *control,
				 const void *buf, size_t len);
int mitee_msgq_receiver_start(struct mitee_msgq_receiver *receiver,
			      struct mitee_msgq_control *control);
int mitee_msgq_receiver_stop(struct mitee_msgq_receiver *receiver);
int mitee_msgq_notifier_start(struct mitee_msgq_notifier *notifier,
			      struct mitee_msgq_control *control);
int mitee_msgq_notifier_stop(struct mitee_msgq_notifier *notifier);
int mitee_msgq_rm_notify(struct notifier_block *nb, unsigned long action, void *data);

#endif
