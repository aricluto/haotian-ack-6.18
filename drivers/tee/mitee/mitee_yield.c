// SPDX-License-Identifier: GPL-2.0-only
/* Gunyah yielding/resume sequence recovered from stock mitee_worker 0x3da0. */
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/string.h>
#include "mitee_rpc_dispatch.h"
#include "mitee_yield.h"

#define MITEE_YIELD_CALL 0x80000000ULL
#define MITEE_YIELD_INTERRUPT 2ULL
#define MITEE_YIELD_RESUME_INTERRUPT 0x80000002ULL

int mitee_yield_init(struct mitee_yield *yield, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data)
{
	if (!yield || !owner || !owner->initialized || !ops || !ops->rpc || !ops->cancel_rpc)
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

static void mitee_yield_close_admission(struct mitee_yield *yield)
{
	unsigned long flags;

	spin_lock_irqsave(&yield->admission_lock, flags);
	WRITE_ONCE(yield->closed, true);
	spin_unlock_irqrestore(&yield->admission_lock, flags);
}

static int mitee_yield_exchange(struct mitee_yield *yield, u32 id,
				struct optee_msg_arg *arg, size_t capacity)
{
	union mitee_call_args call = { .words = { MITEE_YIELD_CALL } };
	union mitee_shm_arg storage;
	struct optee_msg_arg *rpc_arg = (void *)storage.bytes;
	struct shm_mem_msg frame;
	u32 frame_id, type;
	int ret;

	ret = mitee_shm_pack(&frame, id, MITEE_REE_REQUEST, arg, capacity);
	if (ret)
		return ret;
	ret = mitee_shm_enqueue(&yield->owner->queue.tx_buf, &frame);
	if (ret)
		return ret;
	for (;;) {
		if (READ_ONCE(yield->closed))
			return -ESHUTDOWN;
		ret = mitee_msgq_owner_call(yield->owner, &call);
		if (ret)
			return ret;
		if (call.words[0] == MITEE_YIELD_INTERRUPT) {
			memset(&call, 0, sizeof(call));
			call.words[0] = MITEE_YIELD_RESUME_INTERRUPT;
			continue;
		}
		ret = mitee_shm_dequeue(&yield->owner->queue.rx_buf, &frame);
		if (ret)
			return ret;
		ret = mitee_shm_unpack(&frame, &frame_id, &type, rpc_arg, sizeof(storage));
		if (ret)
			return ret;
		if (type == MITEE_REE_RESPONSE) {
			if (frame_id != id || rpc_arg->num_params != arg->num_params)
				return -EPROTO;
			memcpy(arg, rpc_arg, OPTEE_MSG_GET_ARG_SIZE(rpc_arg->num_params));
			return 0;
		}
		if (type != MITEE_RPC_REQUEST)
			return -EPROTO;
		rpc_arg->ret_origin = MITEE_RPC_ORIGIN_COMMS;
		ret = yield->ops->rpc(yield->data, rpc_arg, sizeof(storage));
		if (ret)
			return ret;
		if (READ_ONCE(yield->closed))
			return -ESHUTDOWN;
		ret = mitee_shm_pack(&frame, frame_id, MITEE_RPC_RESUME, rpc_arg, sizeof(storage));
		if (ret)
			return ret;
		ret = mitee_shm_enqueue(&yield->owner->queue.tx_buf, &frame);
		if (ret)
			return ret;
		memset(&call, 0, sizeof(call));
		call.words[0] = MITEE_YIELD_CALL;
	}
}

int mitee_yield_call(struct mitee_yield *yield, struct optee_msg_arg *arg, size_t capacity)
{
	unsigned long flags;
	u32 id;
	int ret;

	if (!yield || !arg || capacity < sizeof(*arg) ||
	    arg->num_params > MITEE_SHM_MAX_PARAMS ||
	    OPTEE_MSG_GET_ARG_SIZE(arg->num_params) > capacity)
		return -EINVAL;
	spin_lock_irqsave(&yield->admission_lock, flags);
	if (yield->closed) {
		spin_unlock_irqrestore(&yield->admission_lock, flags);
		return -ESHUTDOWN;
	}
	yield->active++;
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	mutex_lock(&yield->call_lock);
	if (READ_ONCE(yield->closed)) {
		ret = -ESHUTDOWN;
		goto out;
	}
	/* Backing is pinned externally until stop drains the entire exchange. */
	if (!yield->owner->queue_owned || !yield->owner->transport_ready ||
	    READ_ONCE(yield->owner->transport.vm_state) != 3) {
		ret = -EAGAIN;
		goto out;
	}
	/* Stock IDR upper bound is exclusive. */
	if (yield->next_id >= INT_MAX - 1)
		yield->next_id = 0;
	id = ++yield->next_id;
	ret = mitee_yield_exchange(yield, id, arg, capacity);
	if (ret) {
		/* A published request cannot be retried on an ambiguous stream. */
		mitee_yield_close_admission(yield);
		mitee_msgq_owner_quiesce(yield->owner);
	}
out:
	mutex_unlock(&yield->call_lock);
	spin_lock_irqsave(&yield->admission_lock, flags);
	yield->active--;
	if (!yield->active)
		wake_up_all(&yield->wait);
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	return ret;
}

int mitee_yield_stop(struct mitee_yield *yield)
{
	unsigned long flags;
	int ret;

	if (!yield)
		return -EINVAL;
	mutex_lock(&yield->stop_lock);
	mitee_yield_close_admission(yield);
	yield->ops->cancel_rpc(yield->data);
	ret = mitee_msgq_owner_quiesce(yield->owner);
	wait_event(yield->wait, !READ_ONCE(yield->active));
	/* Pair with the final decrement/wake before caller releases this context. */
	spin_lock_irqsave(&yield->admission_lock, flags);
	spin_unlock_irqrestore(&yield->admission_lock, flags);
	mutex_unlock(&yield->stop_lock);
	return ret;
}
