// SPDX-License-Identifier: GPL-2.0-only
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/string.h>
#include "mitee_msgq_ops.h"

#define MITEE_MSG_MAGIC 0x5147534D4F414958ULL

static inline u32 rd32(const void *p, size_t off)
{
	u32 v;
	memcpy(&v, (const u8 *)p + off, sizeof(v));
	return v;
}

static inline s32 rds32(const void *p, size_t off)
{
	return (s32)rd32(p, off);
}

static inline u64 rd64(const void *p, size_t off)
{
	u64 v;
	memcpy(&v, (const u8 *)p + off, sizeof(v));
	return v;
}

static inline void wr32(void *p, size_t off, u32 v)
{
	memcpy((u8 *)p + off, &v, sizeof(v));
}

static inline void wr64(void *p, size_t off, u64 v)
{
	memcpy((u8 *)p + off, &v, sizeof(v));
}

extern int gh_msgq_cancel(void *msgq);
extern int gh_msgq_send(void *msgq, const void *buf, size_t len, unsigned long flags);

int mitee_msgq_pack_call(void *buf, size_t len, const union mitee_call_args *args)
{
	u32 type;

	if (len < 80 || !buf || !args)
		return -EINVAL;
	memset(buf, 0, 80);
	wr64(buf, 0, MITEE_MSG_MAGIC);
	type = rds32(args, 0) >= 0 ? MITEE_MSGQ_FASTCALL : MITEE_MSGQ_CALL;
	wr32(buf, 8, type);
	wr64(buf, 12, 0x800000000028ULL);
	memcpy((u8 *)buf + 40, args, 40);
	return 0;
}

int mitee_msgq_unpack_reply(const void *buf, size_t len, u32 *type,
			    union mitee_call_args *out)
{
	u32 msg_type, payload_len;

	if (!buf || !type || !out || len < 40 || len > 240)
		return -EINVAL;
	if (rd64(buf, 0) != MITEE_MSG_MAGIC)
		return -EPROTO;
	payload_len = rd32(buf, 12);
	if (len - 40 < payload_len)
		return -EMSGSIZE;
	msg_type = rd32(buf, 8);
	if (msg_type != MITEE_MSGQ_REPLY &&
	    msg_type != MITEE_MSGQ_FASTCALL_REPLY)
		return -EPROTO;
	if (payload_len != 40)
		return -EMSGSIZE;
	memcpy(out, (const u8 *)buf + 40, 40);
	*type = msg_type;
	return 0;
}

int mitee_msgq_unpack_control(const void *buf, size_t len, u32 *cmd)
{
	u32 payload_len, value;

	if (!cmd)
		return -EINVAL;
	if (!buf || len < 40 || len > 240)
		return -EINVAL;
	if (rd64(buf, 0) != MITEE_MSG_MAGIC)
		return -EPROTO;
	payload_len = rd32(buf, 12);
	if (len - 40 < payload_len)
		return -EMSGSIZE;
	if (rd32(buf, 8) != MITEE_MSGQ_CONTROL || rds32(buf, 16) > -2147418113)
		return -EPROTO;
	if (payload_len != 0)
		return -EMSGSIZE;
	value = rd32(buf, 20);
	if (value > 2)
		return -EOPNOTSUPP;
	*cmd = value;
	return 0;
}

int mitee_msgq_pack_control_reply(void *out, size_t out_len,
				  const void *req, size_t req_len,
				  const union mitee_call_args *reply)
{
	size_t need = reply ? 80 : 40;
	u32 payload_len, cmd;

	if (!out)
		return -EINVAL;
	if (out_len < need)
		return -EINVAL;
	if (!req || req_len < 40 || req_len > 240)
		return -EINVAL;
	if (rd64(req, 0) != MITEE_MSG_MAGIC)
		return -EPROTO;
	payload_len = rd32(req, 12);
	if (req_len - 40 < payload_len)
		return -EMSGSIZE;
	if (rd32(req, 8) != MITEE_MSGQ_CONTROL || rds32(req, 16) > -2147418113)
		return -EPROTO;
	if (payload_len != 0)
		return -EMSGSIZE;
	cmd = rd32(req, 20);
	if (cmd > 2)
		return -EOPNOTSUPP;
	if (cmd != (reply ? 1 : 0))
		return -EINVAL;
	memcpy(out, req, 40);
	wr32(out, 16, rd32(out, 16) | 0x8000);
	if (reply) {
		wr64(out, 8, 0x2800000002ULL);
		memcpy((u8 *)out + 40, reply, 40);
	}
	return 0;
}

void mitee_msgq_replies_init(struct mitee_msgq_replies *replies)
{
	if (!replies)
		return;
	memset(replies, 0, sizeof(*replies));
	spin_lock_init(&replies->lock);
	init_waitqueue_head(&replies->event_wait);
	init_waitqueue_head(&replies->fast_wait);
}

int mitee_msgq_replies_push(struct mitee_msgq_replies *replies,
			    enum mitee_msgq_type type,
			    const union mitee_call_args *args)
{
	unsigned long flags;
	int ret = 0;
	u32 idx, next;

	if (((u32)type & ~1u) != MITEE_MSGQ_REPLY || !replies || !args)
		return -EINVAL;
	spin_lock_irqsave(&replies->lock, flags);
	if (replies->last_error) {
		ret = replies->last_error;
		goto out;
	}
	if (type == MITEE_MSGQ_FASTCALL_REPLY) {
		if (replies->fast_valid) {
			ret = -ENOSPC;
			goto out;
		}
		replies->fast = *args;
		replies->fast_valid = true;
	} else {
		idx = replies->head;
		next = (idx + 1) & 31;
		if (next == replies->tail) {
			ret = -ENOSPC;
			goto out;
		}
		replies->events[idx] = *args;
		replies->head = next;
	}
out:
	spin_unlock_irqrestore(&replies->lock, flags);
	if (!ret) {
		if (type == MITEE_MSGQ_REPLY)
			wake_up(&replies->event_wait);
		else
			wake_up(&replies->fast_wait);
	}
	return ret;
}

int mitee_msgq_replies_try_pop(struct mitee_msgq_replies *replies,
			       enum mitee_msgq_type type,
			       union mitee_call_args *args)
{
	unsigned long flags;
	int ret;
	u32 idx;

	if (((u32)type & ~1u) != MITEE_MSGQ_REPLY || !replies || !args)
		return -EINVAL;
	spin_lock_irqsave(&replies->lock, flags);
	ret = replies->last_error;
	if (ret)
		goto out;
	if (type == MITEE_MSGQ_FASTCALL_REPLY) {
		if (!replies->fast_valid) {
			ret = -EAGAIN;
			goto out;
		}
		*args = replies->fast;
		memset(&replies->fast, 0, sizeof(replies->fast));
		replies->fast_valid = false;
		ret = 0;
	} else {
		if (replies->head == replies->tail) {
			ret = -EAGAIN;
			goto out;
		}
		idx = replies->tail;
		*args = replies->events[idx];
		memset(&replies->events[idx], 0, sizeof(replies->events[idx]));
		replies->tail = (idx + 1) & 31;
		ret = 0;
	}
out:
	spin_unlock_irqrestore(&replies->lock, flags);
	return ret;
}

int mitee_msgq_replies_wait(struct mitee_msgq_replies *replies,
			    enum mitee_msgq_type type,
			    union mitee_call_args *args)
{
	struct wait_queue_entry wait;
	unsigned long flags;
	int ret;

	if (((u32)type & ~1u) != MITEE_MSGQ_REPLY || !replies || !args)
		return -EINVAL;
	for (;;) {
		ret = mitee_msgq_replies_try_pop(replies, type, args);
		if (ret != -EAGAIN)
			return ret;
		spin_lock_irqsave(&replies->lock, flags);
		if (replies->last_error) {
			spin_unlock_irqrestore(&replies->lock, flags);
			continue;
		}
		if (type == MITEE_MSGQ_REPLY) {
			bool empty = replies->head == replies->tail;
			spin_unlock_irqrestore(&replies->lock, flags);
			if (!empty)
				continue;
		} else {
			bool empty = !replies->fast_valid;
			spin_unlock_irqrestore(&replies->lock, flags);
			if (!empty)
				continue;
		}
		init_wait_entry(&wait, 0);
		for (;;) {
			prepare_to_wait_event(type == MITEE_MSGQ_REPLY ?
					      &replies->event_wait :
					      &replies->fast_wait,
					      &wait, TASK_UNINTERRUPTIBLE);
			spin_lock_irqsave(&replies->lock, flags);
			if (replies->last_error) {
				spin_unlock_irqrestore(&replies->lock, flags);
				break;
			}
			if (type == MITEE_MSGQ_REPLY) {
				bool ready = replies->head != replies->tail;
				spin_unlock_irqrestore(&replies->lock, flags);
				if (ready)
					break;
			} else {
				bool ready = replies->fast_valid;
				spin_unlock_irqrestore(&replies->lock, flags);
				if (ready)
					break;
			}
			schedule();
		}
		finish_wait(type == MITEE_MSGQ_REPLY ? &replies->event_wait :
			    &replies->fast_wait, &wait);
	}
}

void mitee_msgq_replies_stop(struct mitee_msgq_replies *replies, int err)
{
	unsigned long flags;
	int final_err;

	if (!replies)
		return;
	spin_lock_irqsave(&replies->lock, flags);
	if (!replies->last_error) {
		if (err != -EAGAIN && err < 0)
			final_err = err;
		else
			final_err = -ESHUTDOWN;
		replies->head = 0;
		replies->tail = 0;
		replies->last_error = final_err;
		replies->fast_valid = false;
		memset(replies->events, 0, sizeof(replies->events));
		memset(&replies->fast, 0, sizeof(replies->fast));
	}
	spin_unlock_irqrestore(&replies->lock, flags);
	wake_up(&replies->event_wait);
	wake_up(&replies->fast_wait);
}

int mitee_msgq_transport_set_state(struct mitee_msgq_transport *transport, u32 state)
{
	int ret = -EINVAL;

	if (!transport || state < 1 || state > 3)
		return -EINVAL;
	mutex_lock(&transport->lock);
	if (transport->closed)
		ret = -ESHUTDOWN;
	else if (state >= transport->vm_state) {
		transport->vm_state = state;
		ret = 0;
	}
	mutex_unlock(&transport->lock);
	return ret;
}

void mitee_msgq_transport_stop_locked(struct mitee_msgq_transport *transport, int err)
{
	transport->closed = true;
	gh_msgq_cancel(transport->msgq_desc);
	transport->vm_state = 0;
	mitee_msgq_replies_stop(&transport->replies, err);
}

int mitee_msgq_transport_init(struct mitee_msgq_transport *transport, void *msgq_desc,
			      u64 static_pa, u64 static_size)
{
	if (!transport)
		return -EINVAL;
	if (IS_ERR_OR_NULL(msgq_desc) ||
	    static_size < 0x200000 ||
	    static_pa + static_size - 1 < static_pa)
		return -EINVAL;
	mutex_init(&transport->lock);
	mutex_init(&transport->fast_lock);
	mitee_msgq_replies_init(&transport->replies);
	transport->msgq_desc = msgq_desc;
	transport->static_pa = static_pa;
	transport->static_size = static_size;
	transport->queue_pa = 0;
	transport->queue_size = 0;
	transport->vm_state = 0;
	transport->closed = false;
	transport->queue_frozen = false;
	return 0;
}

void mitee_msgq_transport_stop(struct mitee_msgq_transport *transport, int err)
{
	if (!transport)
		return;
	WRITE_ONCE(transport->closed, true);
	gh_msgq_cancel(transport->msgq_desc);
	mitee_msgq_replies_stop(&transport->replies, err);
	mutex_lock(&transport->lock);
	WRITE_ONCE(transport->closed, true);
	gh_msgq_cancel(transport->msgq_desc);
	WRITE_ONCE(transport->vm_state, 0);
	mitee_msgq_replies_stop(&transport->replies, err);
	mutex_unlock(&transport->lock);
}

int mitee_msgq_transport_receive(struct mitee_msgq_transport *transport,
				 const void *buf, size_t len)
{
	union mitee_call_args args = {};
	u32 type = 0;
	int ret;

	if (!transport)
		return -EINVAL;
	if (READ_ONCE(transport->closed))
		return -ESHUTDOWN;
	if (READ_ONCE(transport->vm_state) < 2)
		return -EAGAIN;
	ret = mitee_msgq_unpack_reply(buf, len, &type, &args);
	if (ret)
		return ret;
	return mitee_msgq_replies_push(&transport->replies, type, &args);
}

int mitee_msgq_transport_send_control(struct mitee_msgq_transport *transport,
				      const void *buf, size_t len)
{
	int ret = -EINVAL;

	if (!transport || !buf || (len != 80 && len != 40))
		return -EINVAL;
	mutex_lock(&transport->lock);
	if (transport->closed) {
		ret = -ESHUTDOWN;
	} else {
		ret = gh_msgq_send(transport->msgq_desc, buf, len, 0);
		if (ret) {
			transport->closed = true;
			gh_msgq_cancel(transport->msgq_desc);
			transport->vm_state = 0;
			mitee_msgq_replies_stop(&transport->replies, ret);
		}
	}
	mutex_unlock(&transport->lock);
	return ret;
}

int mitee_msgq_transport_freeze_queue(struct mitee_msgq_transport *transport,
				      u64 *pa_out, u64 *size_out)
{
	int ret = -EINVAL;

	if (!transport || !pa_out || !size_out)
		return -EINVAL;
	mutex_lock(&transport->lock);
	if (transport->closed) {
		ret = -ESHUTDOWN;
	} else if (transport->queue_pa &&
		   transport->queue_pa <= 0xffffffffffffd000ULL &&
		   transport->queue_size == 12288) {
		*pa_out = transport->queue_pa;
		*size_out = transport->queue_size;
		transport->queue_frozen = true;
		ret = 0;
	}
	mutex_unlock(&transport->lock);
	return ret;
}

