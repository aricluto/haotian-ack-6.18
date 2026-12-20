// SPDX-License-Identifier: GPL-2.0-only
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/string.h>
#include "mitee_yield.h"
#include "mitee_shm.h"

int mitee_yield_init(struct mitee_yield *yield, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data)
{
	if (!yield || !owner || !ops || !owner->initialized)
		return -EINVAL;
	if (!ops->call || !ops->cancel_rpc)
		return -EINVAL;
	memset(yield, 0, sizeof(*yield));
	mutex_init(&yield->call_lock);
	mutex_init(&yield->stop_lock);
	spin_lock_init(&yield->admission_lock);
	init_waitqueue_head(&yield->wait);
	yield->owner = owner;
	yield->ops = ops;
	yield->data = data;
	return 0;
}

void mitee_yield_close_admission(struct mitee_yield *yield)
{
	unsigned long flags;

	spin_lock_irqsave(&yield->admission_lock, flags);
	yield->closed = true;
	spin_unlock_irqrestore(&yield->admission_lock, flags);
}

int mitee_yield_stop(struct mitee_yield *yield)
{
	struct wait_queue_entry wait;
	unsigned long flags;
	int ret;

	if (!yield)
		return -EINVAL;
	mutex_lock(&yield->stop_lock);
	spin_lock_irqsave(&yield->admission_lock, flags);
	yield->closed = true;
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	yield->ops->cancel_rpc(yield->data);
	ret = mitee_msgq_owner_quiesce(yield->owner);
	if (yield->active) {
		init_wait_entry(&wait, 0);
		for (;;) {
			prepare_to_wait_event(&yield->wait, &wait, TASK_UNINTERRUPTIBLE);
			if (!yield->active)
				break;
			schedule();
		}
		finish_wait(&yield->wait, &wait);
	}
	spin_lock_irqsave(&yield->admission_lock, flags);
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	mutex_unlock(&yield->stop_lock);
	return ret;
}

int mitee_yield_exchange(struct mitee_yield *yield, u32 id, void *arg, size_t len)
{
	u8 srca_storage[224] = {};
	struct optee_msg_arg *srca = (struct optee_msg_arg *)srca_storage;
	union mitee_call_args call_args = {};
	struct shm_mem_msg frame = {};
	u32 meta[2] = {};
	const u32 *src = arg;
	int ret;

	memset(&call_args, 0, sizeof(call_args));
	call_args.keys[0] = 0x80000000ULL;
	ret = mitee_shm_pack(&frame, id, 1, (const struct optee_msg_arg *)arg, len);
	if (ret)
		return ret;
	ret = mitee_shm_enqueue(&yield->owner->queue.tx_buf, &frame);
	if (ret)
		return ret;
	if (yield->closed)
		return -ESHUTDOWN;
	for (;;) {
		u64 next_cmd;

		if (yield->closed)
			return -ESHUTDOWN;
		ret = mitee_msgq_owner_call(yield->owner, &call_args);
		if (ret)
			return ret;
		if (call_args.keys[0] == 2) {
			next_cmd = 0x80000002ULL;
		} else {
			ret = mitee_shm_dequeue(&yield->owner->queue.rx_buf, &frame);
			if (ret)
				return ret;
			ret = mitee_shm_unpack(&frame, &meta[1], &meta[0], srca, 0xE0);
			if (ret)
				return ret;
			if (meta[0] != 0x80000002) {
				u32 n;
				if (meta[0] != 0x80000001 || meta[1] != id)
					return -EPROTO;
				n = srca->num_params;
				if (n != src[7])
					return -EPROTO;
				if (n > 6)
					return -EPROTO;
				memcpy(arg, srca, 32 * (size_t)n + 32);
				return 0;
			}
			srca->ret_origin = 2;
			ret = yield->ops->call(yield->data, srca, 224);
			if (ret)
				return ret;
			if (yield->closed)
				return -ESHUTDOWN;
			ret = mitee_shm_pack(&frame, meta[1], 2, srca, 224);
			if (ret)
				return ret;
			ret = mitee_shm_enqueue(&yield->owner->queue.tx_buf, &frame);
			if (ret)
				return ret;
			next_cmd = 0x80000000ULL;
		}
		memset(&call_args, 0, sizeof(call_args));
		call_args.keys[0] = next_cmd;
	}
}

int mitee_yield_call(struct mitee_yield *yield, void *arg, size_t len)
{
	u32 *params = arg;
	unsigned long flags;
	u32 n, id;
	int ret;

	if (!yield || !arg || len < 32)
		return -EINVAL;
	n = params[7];
	if (n > 6 || len < 32 * (size_t)n + 32)
		return -EINVAL;
	spin_lock_irqsave(&yield->admission_lock, flags);
	if (yield->closed) {
		spin_unlock_irqrestore(&yield->admission_lock, flags);
		return -ESHUTDOWN;
	}
	yield->active++;
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	mutex_lock(&yield->call_lock);
	if (yield->closed) {
		ret = -ESHUTDOWN;
	} else if (yield->owner->queue_owned &&
		   yield->owner->transport_ready &&
		   yield->owner->transport.vm_state == 3) {
		id = yield->next_id;
		if (id < 0x7ffffffe)
			id++;
		else
			id = 1;
		yield->next_id = id;
		ret = mitee_yield_exchange(yield, id, arg, len);
		if (ret) {
			mitee_yield_close_admission(yield);
			mitee_msgq_owner_quiesce(yield->owner);
		}
	} else {
		ret = -EAGAIN;
	}
	mutex_unlock(&yield->call_lock);
	spin_lock_irqsave(&yield->admission_lock, flags);
	yield->active--;
	if (!yield->active)
		wake_up(&yield->wait);
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	return ret;
}

