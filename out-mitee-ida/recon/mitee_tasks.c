// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "mitee_shm.h"
#include "mitee_tasks.h"
#include "mitee_yield.h"

#define MITEE_TASK_MSG_CALL	0x80000000ULL
#define MITEE_TASK_MSG_CALL2	0x80000002ULL
#define MITEE_TASK_MSG_RSP	0x80000001U
#define MITEE_TASK_MSG_CB	0x80000002U
#define MITEE_TASK_MAX_WORKERS	15u
#define MITEE_TASK_MAX_PARAMS	6u

static int mitee_tasks_worker(void *data);

int mitee_tasks_init(struct mitee_tasks *tasks, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data)
{
	if (!tasks || !owner || !ops || !owner->initialized)
		return -EINVAL;
	if (!ops->call || !ops->cancel_rpc)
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

void mitee_tasks_abort(struct mitee_tasks *tasks, int err)
{
	struct mitee_task *task;
	u32 id = 0;
	void *entry;

	mutex_lock(&tasks->lock);
	if (tasks->closed) {
		wake_up(&tasks->work_wait);
		mutex_unlock(&tasks->lock);
		return;
	}
	tasks->closed = true;
	tasks->error = (err >= 0) ? -ESHUTDOWN : err;
	while ((entry = idr_get_next(&tasks->ids, (int *)&id)) != NULL) {
		task = entry;
		if (task->state != MITEE_TASK_DONE) {
			if (task->state == MITEE_TASK_QUEUED) {
				list_del(&task->link);
				INIT_LIST_HEAD(&task->link);
			}
			task->error = tasks->error;
			task->state = MITEE_TASK_DONE;
			complete_all(&task->done);
		}
		id++;
	}
	tasks->queued = 0;
	wake_up(&tasks->work_wait);
	mutex_unlock(&tasks->lock);
	tasks->ops->cancel_rpc(tasks->data);
	mitee_msgq_owner_quiesce(tasks->owner);
}

int mitee_tasks_stop_locked(struct mitee_tasks *tasks)
{
	struct wait_queue_entry wait;
	u32 i;
	int ret;

	mitee_tasks_abort(tasks, -ESHUTDOWN);
	tasks->ops->cancel_rpc(tasks->data);
	ret = mitee_msgq_owner_quiesce(tasks->owner);
	wake_up(&tasks->work_wait);
	if (tasks->worker_count) {
		for (i = 0; i < tasks->worker_count; i++)
			if (tasks->workers[i])
				kthread_stop_put(tasks->workers[i]);
		kfree(tasks->workers);
		tasks->workers = NULL;
		tasks->worker_count = 0;
	}
	if (tasks->active) {
		init_wait_entry(&wait, 0);
		for (;;) {
			prepare_to_wait_event(&tasks->drain_wait, &wait,
					      TASK_UNINTERRUPTIBLE);
			if (!tasks->active)
				break;
			schedule();
		}
		finish_wait(&tasks->drain_wait, &wait);
	}
	mutex_lock(&tasks->lock);
	if (tasks->ids_live) {
		idr_destroy(&tasks->ids);
		tasks->ids_live = false;
	}
	tasks->started = false;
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

int mitee_tasks_start_affinity(struct mitee_tasks *tasks, u32 count,
			       void *affinity)
{
	struct task_struct *worker;
	u32 i;
	int ret;

	if (!tasks || !count || count > MITEE_TASK_MAX_WORKERS)
		return -EINVAL;
	mutex_lock(&tasks->stop_lock);
	mutex_lock(&tasks->lock);
	if (tasks->closed) {
		mutex_unlock(&tasks->lock);
		mutex_unlock(&tasks->stop_lock);
		return -ESHUTDOWN;
	}
	if (tasks->started) {
		mutex_unlock(&tasks->lock);
		mutex_unlock(&tasks->stop_lock);
		return -EBUSY;
	}
	mutex_unlock(&tasks->lock);
	tasks->workers = kzalloc(sizeof(*tasks->workers) * count, GFP_KERNEL);
	if (!tasks->workers) {
		ret = -ENOMEM;
		goto out;
	}
	for (i = 0; i < count; i++) {
		worker = kthread_create_on_node(mitee_tasks_worker, tasks,
						NUMA_NO_NODE, "mitee-task/%u", i);
		if (IS_ERR(worker)) {
			ret = (int)PTR_ERR(worker);
			mitee_tasks_stop_locked(tasks);
			goto out;
		}
		if (affinity)
			kthread_bind_mask(worker, affinity);
		get_task_struct(worker);
		tasks->workers[tasks->worker_count++] = worker;
	}
	mutex_lock(&tasks->lock);
	tasks->started = true;
	mutex_unlock(&tasks->lock);
	for (i = 0; i < count; i++)
		wake_up_process(tasks->workers[i]);
	ret = 0;
out:
	mutex_unlock(&tasks->stop_lock);
	return ret;
}

int mitee_tasks_start(struct mitee_tasks *tasks, u32 count)
{
	return mitee_tasks_start_affinity(tasks, count, NULL);
}

static int mitee_tasks_worker(void *data)
{
	struct mitee_tasks *tasks = data;
	struct mitee_task *task;
	struct shm_mem_msg frame;
	u8 srca_storage[224];
	struct optee_msg_arg *srca = (struct optee_msg_arg *)srca_storage;
	union mitee_call_args call_args;
	struct wait_queue_entry wait;
	u32 meta[2];
	size_t len;
	u32 id;
	int ret;

	for (;;) {
		if (!tasks->closed && !tasks->queued) {
			if (kthread_should_stop())
				return 0;
			init_wait_entry(&wait, 0);
			prepare_to_wait_event(&tasks->work_wait, &wait,
					      TASK_UNINTERRUPTIBLE);
			if (!tasks->closed) {
				for (;;) {
					if (tasks->queued)
						break;
					if (kthread_should_stop())
						break;
					schedule();
					prepare_to_wait_event(&tasks->work_wait,
							      &wait,
							      TASK_UNINTERRUPTIBLE);
					if (tasks->closed)
						break;
				}
			}
			finish_wait(&tasks->work_wait, &wait);
		}
		if (tasks->closed || kthread_should_stop())
			return 0;

		memset(&frame, 0, sizeof(frame));
		mutex_lock(&tasks->lock);
		if (tasks->closed) {
			ret = tasks->error;
		} else if (list_empty(&tasks->pending)) {
			mutex_unlock(&tasks->lock);
			continue;
		} else {
			task = list_first_entry(&tasks->pending,
						struct mitee_task, link);
			ret = mitee_shm_pack(&frame, (u32)task->id, 1,
					     (const struct optee_msg_arg *)task->arg,
					     task->capacity);
			if (!ret) {
				ret = mitee_shm_enqueue(&tasks->owner->queue.tx_buf,
							&frame);
				if (!ret) {
					list_del(&task->link); INIT_LIST_HEAD(&task->link);
					tasks->queued--;
					task->state = MITEE_TASK_SENT;
					mutex_unlock(&tasks->lock);
					goto transmit;
				}
			}
		}
		mutex_unlock(&tasks->lock);
		if (ret == -EAGAIN)
			continue;
		if (ret)
			goto fail;

transmit:
		memset(&call_args, 0, sizeof(call_args));
		call_args.keys[0] = MITEE_TASK_MSG_CALL;
		if (tasks->closed) {
			ret = -ESHUTDOWN;
			goto fail;
		}
		memset(&frame, 0, sizeof(frame));
		memset(srca_storage, 0, sizeof(srca_storage));
		meta[0] = 0;
		meta[1] = 0;
		for (;;) {
			ret = mitee_msgq_owner_call(tasks->owner, &call_args);
			if (ret)
				goto fail;
			if (call_args.keys[0] == 2) {
				memset(&call_args, 0, sizeof(call_args));
				call_args.keys[0] = MITEE_TASK_MSG_CALL2;
				if (tasks->closed) {
					ret = -ESHUTDOWN;
					goto fail;
				}
				continue;
			}
			ret = mitee_shm_dequeue(&tasks->owner->queue.rx_buf,
						&frame);
			if (ret)
				goto fail;
			ret = mitee_shm_unpack(&frame, &meta[1], &meta[0],
					       srca, 224);
			if (ret)
				goto fail;
			if (meta[0] == MITEE_TASK_MSG_CB) {
				srca->ret_origin = 2;
				ret = tasks->ops->call(tasks->data, srca, 224);
				if (ret)
					goto fail;
				if (tasks->closed) {
					ret = -ESHUTDOWN;
					goto fail;
				}
				ret = mitee_shm_pack(&frame, meta[1], 2,
						     srca, 224);
				if (ret)
					goto fail;
				ret = mitee_shm_enqueue(&tasks->owner->queue.tx_buf,
							&frame);
				if (ret)
					goto fail;
				memset(&call_args, 0, sizeof(call_args));
				call_args.keys[0] = MITEE_TASK_MSG_CALL;
				if (tasks->closed) {
					ret = -ESHUTDOWN;
					goto fail;
				}
				continue;
			}
			if (meta[0] != MITEE_TASK_MSG_RSP) {
				ret = -EPROTO;
				goto fail;
			}
			id = meta[1];
			mutex_lock(&tasks->lock);
			if (tasks->closed) {
				ret = tasks->error;
				mutex_unlock(&tasks->lock);
				if (!ret)
					break;
				goto fail;
			}
			if (id >= 1 && id <= 0x7ffffffeU) {
				task = idr_find(&tasks->ids, (int)id);
				if (task && task->state == MITEE_TASK_SENT &&
				    srca->num_params == task->type) {
					len = 32 * (size_t)srca->num_params + 32;
					if (len <= task->capacity &&
					    srca->num_params <= MITEE_TASK_MAX_PARAMS) {
						memcpy(task->arg, srca, len);
						task->error = 0;
						task->state = MITEE_TASK_DONE;
						complete_all(&task->done);
						mutex_unlock(&tasks->lock);
						break;
					}
				}
			}
			mutex_unlock(&tasks->lock);
			ret = -EPROTO;
			goto fail;
		}
		continue;
fail:
		mitee_tasks_abort(tasks, ret);
		return ret;
	}
}

int mitee_tasks_call(struct mitee_tasks *tasks, void *arg, size_t capacity)
{
	const struct optee_msg_arg *msg = arg;
	struct mitee_msgq_owner *owner;
	struct mitee_task *task;
	u32 n;
	int ret;

	if (!tasks || !msg || capacity < 32)
		return -EINVAL;
	n = msg->num_params;
	if (n > MITEE_TASK_MAX_PARAMS ||
	    capacity < 32 * (size_t)n + 32)
		return -EINVAL;
	mutex_lock(&tasks->lock);
	if (tasks->closed) {
		ret = tasks->error;
		goto out;
	}
	owner = tasks->owner;
	if (!tasks->started || !owner->queue_owned ||
	    !owner->transport_ready || owner->transport.vm_state != 3) {
		ret = -EAGAIN;
		goto out;
	}
	if (tasks->active > 14) {
		ret = -EBUSY;
		goto out;
	}
	tasks->active++;
	mutex_unlock(&tasks->lock);
	task = kzalloc(sizeof(*task), GFP_KERNEL);
	mutex_lock(&tasks->lock);
	if (!task) {
		ret = -ENOMEM;
	} else if (tasks->closed) {
		ret = tasks->error;
		kfree(task);
	} else {
		task->arg = arg;
		task->capacity = capacity;
		task->type = n;
		init_completion(&task->done);
		task->id = idr_alloc(&tasks->ids, task, 1, 0x7fffffff,
				     GFP_KERNEL);
		if (task->id < 0) {
			ret = task->id;
			kfree(task);
		} else {
			list_add_tail(&task->link, &tasks->pending);
			tasks->queued++;
			wake_up(&tasks->work_wait);
			mutex_unlock(&tasks->lock);
			wait_for_completion(&task->done);
			mutex_lock(&tasks->lock);
			ret = task->error;
			idr_remove(&tasks->ids, task->id);
			kfree(task);
		}
	}
	if (--tasks->active == 0)
		wake_up(&tasks->drain_wait);
out:
	mutex_unlock(&tasks->lock);
	return ret;
}

