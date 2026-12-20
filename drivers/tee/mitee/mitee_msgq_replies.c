// SPDX-License-Identifier: GPL-2.0-only
/* Stock receive/consume paths: .text 0x6658, 0x66d4, 0x5984 and 0x5b00. */
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/sched.h>
#include "mitee_msgq_replies.h"

static bool mitee_msgq_reply_type(enum mitee_msgq_type type)
{
	return type == MITEE_MSGQ_REPLY || type == MITEE_MSGQ_FASTCALL_REPLY;
}

void mitee_msgq_replies_init(struct mitee_msgq_replies *replies)
{
	memset(replies, 0, sizeof(*replies));
	spin_lock_init(&replies->lock);
	init_waitqueue_head(&replies->event_wait);
	init_waitqueue_head(&replies->fast_wait);
}

int mitee_msgq_replies_push(struct mitee_msgq_replies *replies,
			  enum mitee_msgq_type type,
			  const union mitee_call_args *args)
{
	unsigned long flags;
	u32 next;
	int ret = 0;

	if (!replies || !args || !mitee_msgq_reply_type(type))
		return -EINVAL;
	spin_lock_irqsave(&replies->lock, flags);
	if (replies->stopped) {
		ret = replies->stopped;
	} else if (type == MITEE_MSGQ_FASTCALL_REPLY) {
		if (replies->fast_valid) {
			ret = -ENOSPC;
		} else {
			replies->fast = *args;
			replies->fast_valid = true;
		}
	} else {
		next = (replies->head + 1) % MITEE_MSGQ_REPLY_SLOTS;
		if (next == replies->tail) {
			ret = -ENOSPC;
		} else {
			replies->events[replies->head] = *args;
			replies->head = next;
		}
	}
	spin_unlock_irqrestore(&replies->lock, flags);
	if (!ret)
		wake_up_all(type == MITEE_MSGQ_REPLY ?
			    &replies->event_wait : &replies->fast_wait);
	return ret;
}

int mitee_msgq_replies_try_pop(struct mitee_msgq_replies *replies,
			     enum mitee_msgq_type type,
			     union mitee_call_args *args)
{
	unsigned long flags;
	int ret = 0;

	if (!replies || !args || !mitee_msgq_reply_type(type))
		return -EINVAL;
	spin_lock_irqsave(&replies->lock, flags);
	if (replies->stopped) {
		ret = replies->stopped;
	} else if (type == MITEE_MSGQ_FASTCALL_REPLY) {
		if (!replies->fast_valid) {
			ret = -EAGAIN;
		} else {
			*args = replies->fast;
			memset(&replies->fast, 0, sizeof(replies->fast));
			replies->fast_valid = false;
		}
	} else if (replies->head == replies->tail) {
		ret = -EAGAIN;
	} else {
		*args = replies->events[replies->tail];
		memset(&replies->events[replies->tail], 0,
		       sizeof(replies->events[replies->tail]));
		replies->tail = (replies->tail + 1) % MITEE_MSGQ_REPLY_SLOTS;
	}
	spin_unlock_irqrestore(&replies->lock, flags);
	return ret;
}

static bool mitee_msgq_replies_ready(struct mitee_msgq_replies *replies,
				     enum mitee_msgq_type type)
{
	unsigned long flags;
	bool ready;

	spin_lock_irqsave(&replies->lock, flags);
	ready = replies->stopped || (type == MITEE_MSGQ_REPLY ?
		replies->head != replies->tail : replies->fast_valid);
	spin_unlock_irqrestore(&replies->lock, flags);
	return ready;
}

int mitee_msgq_replies_wait(struct mitee_msgq_replies *replies,
			  enum mitee_msgq_type type,
			  union mitee_call_args *args)
{
	wait_queue_head_t *wait;
	int ret;

	if (!replies || !args || !mitee_msgq_reply_type(type))
		return -EINVAL;
	wait = type == MITEE_MSGQ_REPLY ? &replies->event_wait : &replies->fast_wait;
	for (;;) {
		ret = mitee_msgq_replies_try_pop(replies, type, args);
		if (ret != -EAGAIN)
			return ret;
		wait_event(*wait, mitee_msgq_replies_ready(replies, type));
	}
}

void mitee_msgq_replies_stop(struct mitee_msgq_replies *replies, int error)
{
	unsigned long flags;

	if (!replies)
		return;
	spin_lock_irqsave(&replies->lock, flags);
	if (!replies->stopped) {
		replies->stopped = error < 0 && error != -EAGAIN ? error : -ESHUTDOWN;
		replies->head = 0;
		replies->tail = 0;
		replies->fast_valid = false;
		memset(replies->events, 0, sizeof(replies->events));
		memset(&replies->fast, 0, sizeof(replies->fast));
	}
	spin_unlock_irqrestore(&replies->lock, flags);
	wake_up_all(&replies->event_wait);
	wake_up_all(&replies->fast_wait);
}
