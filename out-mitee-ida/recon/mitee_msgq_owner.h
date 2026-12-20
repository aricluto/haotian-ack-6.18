/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_OWNER_H
#define _MITEE_MSGQ_OWNER_H
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_msg_queue.h"
#include "mitee_msgq_control.h"
#include "mitee_msgq_platform.h"
#include "mitee_msgq_receiver.h"

struct mitee_msgq_owner {
	struct mutex lifecycle_lock;
	spinlock_t admission_lock;
	wait_queue_head_t callers_wait;
	u32 active_callers;
	bool initialized;
	bool accepting;
	bool queue_owned;
	bool transport_ready;
	bool control_ready;
	int cleanup_error;
	void *msgq_desc;
	struct mitee_msg_queue queue;
	struct mitee_msgq_transport transport;
	struct mitee_msgq_control control;
	struct mitee_msgq_receiver receiver;
	struct mitee_msgq_notifier notifier;
};

int mitee_msgq_owner_init(struct mitee_msgq_owner *owner);
int mitee_msgq_owner_open(struct mitee_msgq_owner *owner,
			  const struct mitee_msgq_platform_config *cfg);
int mitee_msgq_owner_close_locked(struct mitee_msgq_owner *owner);
int mitee_msgq_owner_close(struct mitee_msgq_owner *owner);
int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args);
int mitee_msgq_owner_quiesce(struct mitee_msgq_owner *owner);

int mitee_msgq_round_trip_call(struct mitee_msgq_transport *transport,
			       union mitee_call_args *args);

#endif
