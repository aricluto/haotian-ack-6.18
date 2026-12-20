/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_YIELD_H
#define _MITEE_YIELD_H

#include "mitee_msgq_owner.h"
#include "mitee_shm_message.h"

struct mitee_yield_ops {
	int (*rpc)(void *data, struct optee_msg_arg *arg, size_t capacity);
	/* Wake RPC waiters without draining or taking their held locks; idempotent. */
	void (*cancel_rpc)(void *data);
};

/* One active request; this does not reproduce stock multiworker IDR routing. */
struct mitee_yield {
	struct mutex call_lock; /* Entire request/RPC/result exchange. */
	struct mutex stop_lock; /* Serializes shutdown callers. */
	spinlock_t admission_lock; /* Protects closed and active. */
	wait_queue_head_t wait;
	struct mitee_msgq_owner *owner;
	const struct mitee_yield_ops *ops;
	void *data;
	unsigned int active;
	u32 next_id;
	bool closed;
};

/* Once per fresh context, before TEE publication; owner may not be open yet. */
int mitee_yield_init(struct mitee_yield *yield, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data);
int mitee_yield_call(struct mitee_yield *yield, struct optee_msg_arg *arg, size_t capacity);
/* Callbacks must not call yielding APIs recursively. */
/* Upper device stop_users hook: drain this before owner_close frees the queue. */
int mitee_yield_stop(struct mitee_yield *yield);
#endif
