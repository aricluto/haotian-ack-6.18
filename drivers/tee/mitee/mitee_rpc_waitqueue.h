/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_RPC_WAITQUEUE_H
#define _MITEE_RPC_WAITQUEUE_H

#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/wait.h>

struct mitee_rpc_waitqueue {
	struct mutex lock; /* Entries, sleeper ownership and close. */
	struct list_head entries;
	wait_queue_head_t drain;
	unsigned int sleepers;
	bool closed;
};

void mitee_rpc_waitqueue_init(struct mitee_rpc_waitqueue *queue);
/* One sleeper per key; a wake before sleep is retained until that sleep. */
int mitee_rpc_waitqueue_call(struct mitee_rpc_waitqueue *queue, u32 key,
			     bool wake, u32 *result);
/* Wake only: never waits for sleepers or takes the callback registry lock. */
void mitee_rpc_waitqueue_cancel(struct mitee_rpc_waitqueue *queue);
/* Cancel and drain sleepers; external owner must exclude future entrants. */
void mitee_rpc_waitqueue_close(struct mitee_rpc_waitqueue *queue);
#endif
