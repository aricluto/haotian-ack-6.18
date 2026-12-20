// SPDX-License-Identifier: GPL-2.0-only
/* Stock task allocation 0x3bbc, worker 0x3da0 and IDR completion 0x43a4. */
#include <linux/compiler.h>
#include <linux/completion.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/kthread.h>
#include <linux/limits.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "mitee_rpc_dispatch.h"
#include "mitee_tasks.h"

#define MITEE_TASK_LIMIT (MITEE_MSG_QUEUE_SLOTS - 1)
#define MITEE_TASK_CALL 0x80000000ULL
#define MITEE_TASK_INTERRUPT 2ULL
#define MITEE_TASK_RESUME_INTERRUPT 0x80000002ULL

enum mitee_task_state {
	MITEE_TASK_QUEUED,
	MITEE_TASK_SENT,
	MITEE_TASK_DONE,
};

struct mitee_task {
	struct list_head link;
	struct completion done;
	struct optee_msg_arg *arg;
	size_t capacity;
	u32 num_params;
	int id;
	int error;
	enum mitee_task_state state;
};

int mitee_tasks_init(struct mitee_tasks *tasks, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data)
{
	if (!tasks || !owner || !owner->initialized || !ops || !ops->rpc || !ops->cancel_rpc)
		return -EINVAL;
	memset(tasks, 0, sizeof(*tasks));
	mutex_init(&tasks->lock);
	mutex_init(&tasks->stop_lock);
	idr_init(&tasks->ids);
	INIT_LIST_HEAD(&tasks->pending);
	init_waitqueue_head(&tasks->work_wait);
	init_waitqueue_head(&tasks->drain_wait);
	tasks->owner = owner;
	tasks->ops = ops;
	tasks->data = data;
	tasks->ids_live = true;
	return 0;
}

static void mitee_tasks_abort(struct mitee_tasks *tasks, int error)
{
	struct mitee_task *task;
	bool first = false;
	int id;

	mutex_lock(&tasks->lock);
	if (!tasks->closed) {
		first = true;
		WRITE_ONCE(tasks->closed, true);
		tasks->error = error < 0 ? error : -ESHUTDOWN;
		idr_for_each_entry(&tasks->ids, task, id) {
			if (task->state == MITEE_TASK_DONE)
				continue;
			if (task->state == MITEE_TASK_QUEUED)
				list_del_init(&task->link);
			task->error = tasks->error;
			task->state = MITEE_TASK_DONE;
			complete_all(&task->done);
		}
		WRITE_ONCE(tasks->queued, 0);
	}
	wake_up_all(&tasks->work_wait);
	mutex_unlock(&tasks->lock);
	if (first) {
		/* Never join this worker or wait for upper callers from a worker. */
		tasks->ops->cancel_rpc(tasks->data);
		mitee_msgq_owner_quiesce(tasks->owner);
	}
}

static int mitee_tasks_publish(struct mitee_tasks *tasks)
{
	struct shm_mem_msg frame;
	struct mitee_task *task;
	int ret;

	mutex_lock(&tasks->lock);
	if (tasks->closed) {
		ret = tasks->error;
		goto out;
	}
	if (list_empty(&tasks->pending)) {
		ret = -EAGAIN;
		goto out;
	}
	task = list_first_entry(&tasks->pending, struct mitee_task, link);
	/* Keep registry lock until no worker can access the caller/task directly. */
	ret = mitee_shm_pack(&frame, task->id, MITEE_REE_REQUEST, task->arg, task->capacity);
	if (ret)
		goto out;
	ret = mitee_shm_enqueue(&tasks->owner->queue.tx_buf, &frame);
	if (ret)
		goto out;
	list_del_init(&task->link);
	WRITE_ONCE(tasks->queued, tasks->queued - 1);
	task->state = MITEE_TASK_SENT;
out:
	mutex_unlock(&tasks->lock);
	return ret;
}

static int mitee_tasks_complete(struct mitee_tasks *tasks, u32 id,
				struct optee_msg_arg *arg)
{
	struct mitee_task *task;
	int ret = 0;

	mutex_lock(&tasks->lock);
	if (tasks->closed) {
		ret = tasks->error;
		goto out;
	}
	if (!id || id >= INT_MAX) {
		ret = -EPROTO;
		goto out;
	}
	task = idr_find(&tasks->ids, id);
	if (!task || task->state != MITEE_TASK_SENT ||
	    arg->num_params != task->num_params ||
	    OPTEE_MSG_GET_ARG_SIZE(arg->num_params) > task->capacity) {
		ret = -EPROTO;
		goto out;
	}
	memcpy(task->arg, arg, OPTEE_MSG_GET_ARG_SIZE(arg->num_params));
	task->error = 0;
	task->state = MITEE_TASK_DONE;
	complete_all(&task->done);
out:
	mutex_unlock(&tasks->lock);
	return ret;
}

static int mitee_tasks_exchange(struct mitee_tasks *tasks)
{
	union mitee_call_args call = { .words = { MITEE_TASK_CALL } };
	union mitee_shm_arg storage;
	struct optee_msg_arg *arg = (void *)storage.bytes;
	struct shm_mem_msg frame;
	u32 id, type;
	int ret;

	for (;;) {
		if (READ_ONCE(tasks->closed))
			return -ESHUTDOWN;
		ret = mitee_msgq_owner_call(tasks->owner, &call);
		if (ret)
			return ret;
		if (call.words[0] == MITEE_TASK_INTERRUPT) {
			memset(&call, 0, sizeof(call));
			call.words[0] = MITEE_TASK_RESUME_INTERRUPT;
			continue;
		}
		ret = mitee_shm_dequeue(&tasks->owner->queue.rx_buf, &frame);
		if (ret)
			return ret;
		ret = mitee_shm_unpack(&frame, &id, &type, arg, sizeof(storage));
		if (ret)
			return ret;
		/* Any worker may complete any SENT task; Gunyah replies have no task ID. */
		if (type == MITEE_REE_RESPONSE)
			return mitee_tasks_complete(tasks, id, arg);
		if (type != MITEE_RPC_REQUEST)
			return -EPROTO;
		arg->ret_origin = MITEE_RPC_ORIGIN_COMMS;
		ret = tasks->ops->rpc(tasks->data, arg, sizeof(storage));
		if (ret)
			return ret;
		if (READ_ONCE(tasks->closed))
			return -ESHUTDOWN;
		ret = mitee_shm_pack(&frame, id, MITEE_RPC_RESUME, arg, sizeof(storage));
		if (ret)
			return ret;
		ret = mitee_shm_enqueue(&tasks->owner->queue.tx_buf, &frame);
		if (ret)
			return ret;
		memset(&call, 0, sizeof(call));
		call.words[0] = MITEE_TASK_CALL;
	}
}

static int mitee_tasks_worker(void *data)
{
	struct mitee_tasks *tasks = data;
	int ret;

	for (;;) {
		wait_event(tasks->work_wait, READ_ONCE(tasks->closed) ||
			   READ_ONCE(tasks->queued) || kthread_should_stop());
		if (READ_ONCE(tasks->closed) || kthread_should_stop())
			return 0;
		ret = mitee_tasks_publish(tasks);
		if (ret == -EAGAIN)
			continue;
		if (!ret)
			ret = mitee_tasks_exchange(tasks);
		if (ret) {
			mitee_tasks_abort(tasks, ret);
			return ret;
		}
	}
}

static int mitee_tasks_stop_locked(struct mitee_tasks *tasks)
{
	unsigned int i;
	int ret;

	mitee_tasks_abort(tasks, -ESHUTDOWN);
	/* Also synchronize an abort in another worker before joining/freeing it. */
	tasks->ops->cancel_rpc(tasks->data);
	ret = mitee_msgq_owner_quiesce(tasks->owner);
	wake_up_all(&tasks->work_wait);
	for (i = 0; i < tasks->worker_count; i++)
		kthread_stop_put(tasks->workers[i]);
	kfree(tasks->workers);
	tasks->workers = NULL;
	tasks->worker_count = 0;
	wait_event(tasks->drain_wait, !READ_ONCE(tasks->active));
	mutex_lock(&tasks->lock);
	tasks->ready = false;
	if (tasks->ids_live) {
		idr_destroy(&tasks->ids);
		tasks->ids_live = false;
	}
	mutex_unlock(&tasks->lock);
	return ret;
}

int mitee_tasks_start_affinity(struct mitee_tasks *tasks, unsigned int workers,
			       const struct cpumask *mask)
{
	struct task_struct *worker;
	unsigned int i;
	int ret = 0;

	if (!tasks || !workers || workers > MITEE_TASK_LIMIT)
		return -EINVAL;
	mutex_lock(&tasks->stop_lock);
	mutex_lock(&tasks->lock);
	if (tasks->closed || tasks->ready) {
		ret = tasks->closed ? -ESHUTDOWN : -EBUSY;
		mutex_unlock(&tasks->lock);
		goto out;
	}
	mutex_unlock(&tasks->lock);
	tasks->workers = kcalloc(workers, sizeof(*tasks->workers), GFP_KERNEL);
	if (!tasks->workers) {
		ret = -ENOMEM;
		goto out;
	}
	for (i = 0; i < workers; i++) {
		worker = kthread_create(mitee_tasks_worker, tasks, "mitee-task/%u", i);
		if (IS_ERR(worker)) {
			ret = PTR_ERR(worker);
			mitee_tasks_stop_locked(tasks);
			goto out;
		}
		if (mask)
			kthread_bind_mask(worker, mask);
		/* Retain early-exited workers until they have been joined. */
		get_task_struct(worker);
		tasks->workers[tasks->worker_count++] = worker;
	}
	mutex_lock(&tasks->lock);
	tasks->ready = true;
	mutex_unlock(&tasks->lock);
	for (i = 0; i < workers; i++)
		wake_up_process(tasks->workers[i]);
out:
	mutex_unlock(&tasks->stop_lock);
	return ret;
}

int mitee_tasks_call(struct mitee_tasks *tasks, struct optee_msg_arg *arg, size_t capacity)
{
	struct mitee_task *task;
	int ret;

	if (!tasks || !arg || capacity < sizeof(*arg) ||
	    arg->num_params > MITEE_SHM_MAX_PARAMS ||
	    OPTEE_MSG_GET_ARG_SIZE(arg->num_params) > capacity)
		return -EINVAL;
	mutex_lock(&tasks->lock);
	if (tasks->closed) {
		ret = tasks->error;
		goto unlock;
	}
	if (!tasks->ready || !tasks->owner->queue_owned ||
	    !tasks->owner->transport_ready || READ_ONCE(tasks->owner->transport.vm_state) != 3) {
		ret = -EAGAIN;
		goto unlock;
	}
	if (tasks->active >= MITEE_TASK_LIMIT) {
		ret = -EBUSY;
		goto unlock;
	}
	WRITE_ONCE(tasks->active, tasks->active + 1);
	mutex_unlock(&tasks->lock);
	task = kzalloc(sizeof(*task), GFP_KERNEL);
	mutex_lock(&tasks->lock);
	if (!task) {
		ret = -ENOMEM;
		goto leave;
	}
	if (tasks->closed) {
		ret = tasks->error;
		goto free;
	}
	task->arg = arg;
	task->capacity = capacity;
	task->num_params = arg->num_params;
	init_completion(&task->done);
	task->id = idr_alloc(&tasks->ids, task, 1, INT_MAX, GFP_KERNEL);
	if (task->id < 0) {
		ret = task->id;
		goto free;
	}
	list_add_tail(&task->link, &tasks->pending);
	WRITE_ONCE(tasks->queued, tasks->queued + 1);
	wake_up_all(&tasks->work_wait);
	mutex_unlock(&tasks->lock);
	wait_for_completion(&task->done);
	mutex_lock(&tasks->lock);
	ret = task->error;
	idr_remove(&tasks->ids, task->id);
free:
	kfree(task);
leave:
	WRITE_ONCE(tasks->active, tasks->active - 1);
	if (!tasks->active)
		wake_up_all(&tasks->drain_wait);
unlock:
	mutex_unlock(&tasks->lock);
	return ret;
}

int mitee_tasks_stop(struct mitee_tasks *tasks)
{
	int ret;

	if (!tasks)
		return -EINVAL;
	mutex_lock(&tasks->stop_lock);
	ret = mitee_tasks_stop_locked(tasks);
	mutex_unlock(&tasks->stop_lock);
	return ret;
}

int mitee_tasks_start(struct mitee_tasks *tasks, unsigned int workers)
{
	return mitee_tasks_start_affinity(tasks, workers, NULL);
}
