// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/ktime.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "mitee_rpc.h"
#include "mitee_tee.h"
#include "mitee_memory.h"

extern struct tee_shm *mitee_supp_shm_alloc(struct mitee_tee *tee, size_t size);
extern u32 mitee_supp_shm_free(struct mitee_tee *tee, struct tee_shm *shm);

void mitee_rpc_waitqueue_init(struct mitee_rpc_waitqueue *queue)
{
	mutex_init(&queue->lock);
	INIT_LIST_HEAD(&queue->entries);
	init_waitqueue_head(&queue->wait);
	queue->sleepers = 0;
	queue->closed = false;
}

void mitee_rpc_waitqueue_cancel(struct mitee_rpc_waitqueue *queue)
{
	struct mitee_rpc_wait_entry *entry;

	mutex_lock(&queue->lock);
	queue->closed = true;
	list_for_each_entry(entry, &queue->entries, link)
		complete_all(&entry->done);
	mutex_unlock(&queue->lock);
}

void mitee_rpc_waitqueue_close(struct mitee_rpc_waitqueue *queue)
{
	struct mitee_rpc_wait_entry *entry, *tmp;
	struct wait_queue_entry wait;

	mutex_lock(&queue->lock);
	queue->closed = true;
	list_for_each_entry(entry, &queue->entries, link)
		complete_all(&entry->done);
	mutex_unlock(&queue->lock);
	if (queue->sleepers) {
		init_wait_entry(&wait, 0);
		for (;;) {
			prepare_to_wait_event(&queue->wait, &wait, TASK_UNINTERRUPTIBLE);
			if (!queue->sleepers)
				break;
			schedule();
		}
		finish_wait(&queue->wait, &wait);
	}
	mutex_lock(&queue->lock);
	list_for_each_entry_safe(entry, tmp, &queue->entries, link) {
		list_del(&entry->link);
		kfree(entry);
	}
	mutex_unlock(&queue->lock);
}

int mitee_rpc_dispatch_init(struct mitee_rpc_dispatch *rpc,
			    const struct mitee_rpc_buffer_ops *ops, void *data)
{
	if (!rpc)
		return -EINVAL;
	if (ops && (!ops->map || !ops->release))
		return -EINVAL;
	mutex_init(&rpc->lock);
	INIT_LIST_HEAD(&rpc->list);
	mitee_rpc_waitqueue_init(&rpc->waitqueue);
	rpc->ops = ops;
	rpc->buffer_data = data;
	rpc->closed = false;
	rpc->async = false;
	return 0;
}

void mitee_rpc_dispatch_cancel(struct mitee_rpc_dispatch *rpc)
{
	if (!rpc)
		return;
	rpc->async = true;
	mitee_rpc_waitqueue_cancel(&rpc->waitqueue);
}

void mitee_rpc_dispatch_close(struct mitee_rpc_dispatch *rpc)
{
	struct mitee_rpc_callback *cb, *tmp;

	if (!rpc)
		return;
	rpc->async = true;
	mitee_rpc_waitqueue_cancel(&rpc->waitqueue);
	mitee_rpc_waitqueue_close(&rpc->waitqueue);
	mutex_lock(&rpc->lock);
	rpc->closed = true;
	list_for_each_entry_safe(cb, tmp, &rpc->list, link) {
		list_del(&cb->link);
		kfree(cb);
	}
	mutex_unlock(&rpc->lock);
}

int mitee_rpc_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 op,
		       mitee_rpc_callback_fn callback,
		       mitee_rpc_context_fn context_callback, void *data)
{
	struct mitee_rpc_callback *cb;
	int ret = 0;

	if (!rpc || !(callback || context_callback))
		return -EINVAL;
	mutex_lock(&rpc->lock);
	if (rpc->closed || rpc->async) {
		ret = -ESHUTDOWN;
		goto out;
	}
	list_for_each_entry(cb, &rpc->list, link) {
		if (cb->module == module && cb->op == op) {
			cb->callback = callback;
			cb->context_callback = context_callback;
			cb->data = data;
			goto out;
		}
	}
	cb = kzalloc(sizeof(*cb), GFP_KERNEL);
	if (!cb) {
		ret = -ENOMEM;
		goto out;
	}
	cb->callback = callback;
	cb->context_callback = context_callback;
	cb->data = data;
	cb->module = module;
	cb->op = op;
	list_add_tail(&cb->link, &rpc->list);
out:
	mutex_unlock(&rpc->lock);
	return ret;
}

int mitee_rpc_callback_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 op,
				mitee_rpc_callback_fn callback)
{
	if (!callback)
		return -EINVAL;
	return mitee_rpc_register(rpc, module, op, callback, NULL, NULL);
}

int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc, u32 module, u32 op,
					mitee_rpc_context_fn callback, void *data)
{
	if (!callback)
		return -EINVAL;
	return mitee_rpc_register(rpc, module, op, NULL, callback, data);
}

int mitee_rpc_waitqueue_call(struct mitee_rpc_waitqueue *queue, u32 key, bool complete_now, int *status)
{
	struct mitee_rpc_wait_entry *entry;
	int ret = 0;

	mutex_lock(&queue->lock);
	if (queue->closed) {
		ret = -ESHUTDOWN;
		goto out;
	}
	list_for_each_entry(entry, &queue->entries, link) {
		if (entry->key == key) {
			*status = 0;
			if (complete_now) {
				complete(&entry->done);
				goto out;
			}
			goto wait_entry;
		}
	}
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry) {
		*status = -65524;
		goto out;
	}
	init_completion(&entry->done);
	entry->key = key;
	list_add_tail(&entry->link, &queue->entries);
	*status = 0;
	if (complete_now) {
		complete(&entry->done);
		goto out;
	}
wait_entry:
	if (entry->unc) {
		*status = -65523;
		goto out;
	}
	entry->unc = true;
	queue->sleepers++;
	mutex_unlock(&queue->lock);
	wait_for_completion(&entry->done);
	mutex_lock(&queue->lock);
	ret = queue->closed ? -ESHUTDOWN : 0;
	list_del(&entry->link);
	kfree(entry);
	queue->sleepers--;
	wake_up(&queue->wait);
out:
	mutex_unlock(&queue->lock);
	return ret;
}

static inline u32 rpc_rd32(const u8 *p, size_t off)
{
	u32 v;
	memcpy(&v, p + off, sizeof(v));
	return v;
}

static inline u64 rpc_rd64(const u8 *p, size_t off)
{
	u64 v;
	memcpy(&v, p + off, sizeof(v));
	return v;
}

static inline void rpc_wr32(u8 *p, size_t off, u32 v)
{
	memcpy(p + off, &v, sizeof(v));
}

static inline void rpc_wr64(u8 *p, size_t off, u64 v)
{
	memcpy(p + off, &v, sizeof(v));
}

u32 mitee_rpc_shm_alloc(struct mitee_tee *tee, void *arg)
{
	u8 *p = arg;
	u64 type, size, pa = 0;
	struct tee_shm *shm;
	struct tee_context *ctx;
	int ret;

	if (rpc_rd32(p, 28) != 1 || rpc_rd64(p, 32) != 1)
		return (u32)-65530;
	type = rpc_rd64(p, 40);
	if (type > 2)
		return (u32)-65530;
	size = rpc_rd64(p, 48);
	if (!size)
		return (u32)-65530;
	if (type != 0) {
		ctx = teedev_open(tee->client);
		if (IS_ERR(ctx))
			return PTR_ERR(ctx) == -EINVAL ? (u32)-65530 : (u32)-65524;
		if (type == 1)
			shm = tee_shm_alloc_priv_buf(ctx, size);
		else
			shm = tee_shm_alloc_kernel_buf(ctx, size);
		teedev_close_context(ctx);
		if (IS_ERR(shm))
			return PTR_ERR(shm) == -EINVAL ? (u32)-65530 : (u32)-65524;
	} else {
		shm = mitee_supp_shm_alloc(tee, size);
		if (IS_ERR(shm))
			return PTR_ERR(shm) == -EINVAL ? (u32)-65530 : (u32)-65524;
	}
	if (!tee_shm_get_pa(shm, 0, &pa)) {
		u32 flags = shm->flags;
		if ((flags & TEE_SHM_POOL) && !(flags & TEE_SHM_DYNAMIC) &&
		    shm->size >= size) {
			ret = mitee_memory_rpc_add(&tee->memory, shm, (u32)type);
			if (!ret) {
				rpc_wr64(p, 32, 10);
				rpc_wr64(p, 40, pa);
				rpc_wr64(p, 48, shm->size);
				rpc_wr64(p, 56, (u64)(unsigned long)shm);
				return 0;
			}
		}
	}
	if (type)
		tee_shm_put(shm);
	else
		mitee_supp_shm_free(tee, shm);
	return (u32)-65530;
}

u32 mitee_rpc_shm_free(struct mitee_tee *tee, void *arg)
{
	u8 *p = arg;
	u64 type;
	struct tee_shm *shm;

	if (rpc_rd32(p, 28) != 1 || rpc_rd64(p, 32) != 1)
		return (u32)-65530;
	type = rpc_rd64(p, 40);
	if (type > 2)
		return (u32)-65530;
	shm = mitee_memory_rpc_take(&tee->memory, rpc_rd64(p, 48), (u32)type);
	if (IS_ERR(shm))
		return (u32)-65530;
	if (type)
		tee_shm_put(shm);
	else
		return mitee_supp_shm_free(tee, shm);
	return 0;
}

int mitee_rpc_dispatch_call(struct mitee_rpc_dispatch *rpc, void *arg, size_t len)
{
	u8 *p = arg;
	u32 n, cmd;
	struct mitee_rpc_callback *cb;
	int ret;

	if (!rpc || !arg || len < 32)
		return -EINVAL;
	n = rpc_rd32(p, 28);
	if (n > 6 || len < 32 * (size_t)n + 32)
		return -EINVAL;
	rpc_wr64(p, 20, 0x2FFFF000AULL);
	if (rpc->async)
		return -ESHUTDOWN;
	cmd = rpc_rd32(p, 0);
	if (cmd != 4) {
		mutex_lock(&rpc->lock);
		if (rpc->closed || rpc->async) {
			mutex_unlock(&rpc->lock);
			return -ESHUTDOWN;
		}
		if (cmd == 90) {
			if (n && (u8)(p[32] - 1) <= 2) {
				list_for_each_entry(cb, &rpc->list, link) {
					if (cb->module == rpc_rd32(p, 48) &&
					    cb->op == rpc_rd32(p, 40)) {
						ret = mitee_rpc_invoke(rpc, cb, arg);
						rpc_wr32(p, 20, (u32)ret);
						mutex_unlock(&rpc->lock);
						return 0;
					}
				}
				mutex_unlock(&rpc->lock);
				return 0;
			}
			rpc_wr32(p, 20, (u32)-65530);
		} else if (cmd == 3) {
			if (n == 1 && p[32] == 2) {
				struct timespec64 ts;
				ktime_get_real_ts64(&ts);
				rpc_wr64(p, 40, (u64)ts.tv_sec);
				rpc_wr64(p, 48, (u64)ts.tv_nsec);
				rpc_wr32(p, 20, 0);
			} else {
				rpc_wr32(p, 20, (u32)-65530);
			}
		}
		mutex_unlock(&rpc->lock);
		return 0;
	}
	if (n == 1 && p[32] == 1 && rpc_rd64(p, 40) < 2) {
		u64 flag = rpc_rd64(p, 40);
		ret = mitee_rpc_waitqueue_call(&rpc->waitqueue, rpc_rd32(p, 48),
					       flag == 1, (int *)(p + 20));
		return ret;
	}
	rpc_wr32(p, 20, (u32)-65530);
	return 0;
}

int mitee_rpc_invoke(struct mitee_rpc_dispatch *rpc, struct mitee_rpc_callback *cb, void *arg)
{
	u8 *p = arg;
	u32 retval = 0;
	struct mitee_rpc_span span = {};
	u64 attr2;
	int ret;

	if (cb->op != 3) {
		if (cb->context_callback)
			return cb->context_callback(cb->data,
				(struct optee_msg_param_value *)(p + 40), NULL, 0, NULL);
		return cb->callback((void *)(p + 40), NULL, 0, NULL);
	}
	if (rpc_rd32(p, 28) != 3 || p[64] > 3)
		return -65530;
	{
		void *param1 = p[64] ? (void *)(p + 72) : NULL;

		attr2 = rpc_rd64(p, 96);
		if ((attr2 & 0xff) == 0) {
			if (cb->context_callback)
				ret = cb->context_callback(cb->data, param1, NULL, 0, &retval);
			else
				ret = cb->callback(param1, NULL, 0, &retval);
			rpc_wr64(p, 112, retval);
			return ret;
		}
		{
			u32 attr = (u32)(attr2 & 0xff);
			u64 size, capacity;
			int map_ret;

			if (attr != 9 && attr != 10 && attr != 11)
				return -65530;
			if (!rpc->ops)
				return -65526;
			if ((u32)(rpc_rd64(p, 112) >> 32) != 0)
				return -65530;
			map_ret = rpc->ops->map(rpc->buffer_data, rpc_rd64(p, 120),
						rpc_rd64(p, 104), rpc_rd64(p, 112),
						attr2, &span);
			if (map_ret)
				return -65530;
			ret = -65530;
			size = rpc_rd64(p, 112);
			capacity = span.capacity;
			if (!span.buffer)
				goto release_span;
			if (capacity < size) {
				ret = -65530;
				goto release_span;
			}
			if (cb->context_callback)
				ret = cb->context_callback(cb->data, param1, span.buffer,
							   (u32)size, &retval);
			else
				ret = cb->callback(param1, span.buffer, (u32)size, &retval);
			if (!ret) {
				if (size < retval)
					ret = -65520;
				else
					ret = 0;
			}
			rpc_wr64(p, 112, retval);
release_span:
			rpc->ops->release(rpc->buffer_data, &span);
			return ret;
		}
	}
}

int mitee_rpc_callback_unregister(struct mitee_rpc_dispatch *rpc, u32 module, u32 op)
{
	struct mitee_rpc_callback *cb, *tmp;
	int ret = -ENOENT;

	if (!rpc)
		return -EINVAL;
	mutex_lock(&rpc->lock);
	list_for_each_entry_safe(cb, tmp, &rpc->list, link) {
		if (cb->module == module && cb->op == op) {
			list_del(&cb->link);
			kfree(cb);
			ret = 0;
			break;
		}
	}
	mutex_unlock(&rpc->lock);
	return ret;
}

