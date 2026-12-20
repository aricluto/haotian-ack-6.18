/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_YIELD_H
#define _MITEE_YIELD_H
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_msgq_owner.h"

struct optee_msg_arg;

struct mitee_yield_ops {
	int (*call)(void *data, struct optee_msg_arg *arg, size_t len);
	void (*cancel_rpc)(void *data);
};

struct mitee_yield {
	struct mutex call_lock;
	struct mutex stop_lock;
	spinlock_t admission_lock;
	wait_queue_head_t wait;
	struct mitee_msgq_owner *owner;
	const struct mitee_yield_ops *ops;
	void *data;
	u32 active;
	u32 next_id;
	bool closed;
};

int mitee_yield_init(struct mitee_yield *yield, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data);
void mitee_yield_close_admission(struct mitee_yield *yield);
int mitee_yield_stop(struct mitee_yield *yield);
int mitee_yield_call(struct mitee_yield *yield, void *arg, size_t len);
int mitee_yield_exchange(struct mitee_yield *yield, u32 id, void *arg, size_t len);

#endif
