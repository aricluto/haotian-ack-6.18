/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TASKS_H
#define _MITEE_TASKS_H

#include <linux/idr.h>
#include <linux/cpumask.h>
#include <linux/list.h>
#include "mitee_yield.h"

/* Explicit source context, not a reconstruction of stock optee structure ABI. */
struct mitee_tasks {
	struct mutex lock; /* Registry, FIFO, task results and admission. */
	struct mutex stop_lock; /* Worker creation and joining. */
	struct idr ids;
	struct list_head pending;
	wait_queue_head_t work_wait;
	wait_queue_head_t drain_wait;
	struct task_struct **workers;
	unsigned int worker_count;
	unsigned int queued;
	unsigned int active;
	struct mitee_msgq_owner *owner;
	const struct mitee_yield_ops *ops;
	void *data;
	int error;
	bool ready;
	bool closed;
	bool ids_live;
};

int mitee_tasks_init(struct mitee_tasks *tasks, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data);
/* Start once; optional affinity is bound before waking newly created workers. */
int mitee_tasks_start(struct mitee_tasks *tasks, unsigned int workers);
int mitee_tasks_start_affinity(struct mitee_tasks *tasks, unsigned int workers,
			       const struct cpumask *mask);
int mitee_tasks_call(struct mitee_tasks *tasks, struct optee_msg_arg *arg, size_t capacity);
/* stop_users: cancel/drain before owner_close; context cannot reopen afterward. */
int mitee_tasks_stop(struct mitee_tasks *tasks);
/* Ops must support concurrent workers and idempotent, concurrent cancellation.
 * RPC uses the supplied shared/supplicant backend context, not a client pointer.
 * Callbacks must not call tasks APIs recursively. Externally prevent new entrants
 * and join all API users, including start/stop, before freeing context.
 * Retain owner, queue, backend and code until stop returns.
 */
#endif
