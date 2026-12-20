/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_REPLIES_H
#define _MITEE_MSGQ_REPLIES_H

#include <linux/spinlock.h>
#include <linux/wait.h>
#include "mitee_msgq_protocol.h"

#define MITEE_MSGQ_REPLY_SLOTS 32U

struct mitee_msgq_replies {
	spinlock_t lock;
	wait_queue_head_t event_wait;
	wait_queue_head_t fast_wait;
	union mitee_call_args events[MITEE_MSGQ_REPLY_SLOTS];
	union mitee_call_args fast;
	u32 head;
	u32 tail;
	bool fast_valid;
	int stopped;
};

void mitee_msgq_replies_init(struct mitee_msgq_replies *replies);
int mitee_msgq_replies_push(struct mitee_msgq_replies *replies,
			  enum mitee_msgq_type type,
			  const union mitee_call_args *args);
int mitee_msgq_replies_try_pop(struct mitee_msgq_replies *replies,
			     enum mitee_msgq_type type,
			     union mitee_call_args *args);
int mitee_msgq_replies_wait(struct mitee_msgq_replies *replies,
			  enum mitee_msgq_type type,
			  union mitee_call_args *args);
/* Permanent stop. Owner must drain all callers before freeing or reinitializing. */
void mitee_msgq_replies_stop(struct mitee_msgq_replies *replies, int error);
#endif
