/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TASKS_H
#define _MITEE_TASKS_H
#include <linux/completion.h>
#include <linux/idr.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_msgq_owner.h"

struct mitee_yield_ops;

enum mitee_task_state {
	MITEE_TASK_QUEUED = 0,
	MITEE_TASK_SENT = 1,
	MITEE_TASK_DONE = 2,
};

struct mitee_task {
	struct list_head link;
	struct completion done;
	void *arg;
	size_t capacity;
	u32 type;
	int id;
	int error;
	enum mitee_task_state state;
};

struct mitee_tasks {
	struct mutex lock;
	struct mutex stop_lock;
	struct idr ids;
	struct list_head pending;
	wait_queue_head_t work_wait;
	wait_queue_head_t drain_wait;
	struct task_struct **workers;
	u32 worker_count;
	u32 queued;
	u32 active;
	struct mitee_msgq_owner *owner;
	const struct mitee_yield_ops *ops;
	void *data;
	int error;
	bool started;
	bool closed;
	bool ids_live;
};

int mitee_tasks_init(struct mitee_tasks *tasks, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data);
void mitee_tasks_abort(struct mitee_tasks *tasks, int err);
int mitee_tasks_stop_locked(struct mitee_tasks *tasks);
int mitee_tasks_stop(struct mitee_tasks *tasks);
int mitee_tasks_start(struct mitee_tasks *tasks, u32 count);
int mitee_tasks_start_affinity(struct mitee_tasks *tasks, u32 count, void *affinity);
int mitee_tasks_call(struct mitee_tasks *tasks, void *arg, size_t capacity);

#endif
