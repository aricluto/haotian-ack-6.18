/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_OWNER_H
#define _MITEE_MSGQ_OWNER_H

#include "mitee_msgq_notifier.h"
#include "mitee_msgq_platform.h"
#include "mitee_msgq_receiver.h"

/* Private context; callers use owner_call, never its embedded transport directly. */
struct mitee_msgq_owner {
	struct mutex lifecycle_lock; /* Serializes open/close/quiesce. */
	spinlock_t admission_lock; /* Protects accepting and active_callers. */
	wait_queue_head_t callers_wait;
	unsigned int active_callers;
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

/* Once per new context; external owner retains it until no future API entrants. */
int mitee_msgq_owner_init(struct mitee_msgq_owner *owner);
/* Reserved backing must outlive close; register before the peer VM starts. */
int mitee_msgq_owner_open(struct mitee_msgq_owner *owner,
			  const struct mitee_msgq_platform_config *config);
int mitee_msgq_owner_call(struct mitee_msgq_owner *owner, union mitee_call_args *args);
/* Stop IO/admission and drain calls without releasing backing or grants. */
int mitee_msgq_owner_quiesce(struct mitee_msgq_owner *owner);
/* Nonzero: retain context/backing, retry close; zero: all owned resources drained. */
int mitee_msgq_owner_close(struct mitee_msgq_owner *owner);
#endif
