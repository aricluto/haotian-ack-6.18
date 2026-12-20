// SPDX-License-Identifier: GPL-2.0-only
/* Call paths recovered from stock haotian .text 0x58ac; see README.md. */
#include <linux/bitops.h>
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/gunyah/gh_msgq.h>
#include <linux/overflow.h>
#include "mitee_msgq_transport.h"

int mitee_msgq_transport_init(struct mitee_msgq_transport *transport,
			      void *msgq_desc, u64 pa, u64 size)
{
	u64 end;

	if (!transport || IS_ERR_OR_NULL(msgq_desc) ||
	    size < MITEE_MSGQ_STATIC_SIZE || check_add_overflow(pa, size - 1, &end))
		return -EINVAL;
	mutex_init(&transport->send_lock);
	mutex_init(&transport->fast_lock);
	mitee_msgq_replies_init(&transport->replies);
	transport->msgq_desc = msgq_desc;
	transport->static_pa = pa;
	transport->static_size = size;
	transport->queue_pa = 0;
	transport->queue_size = 0;
	transport->vm_state = 0;
	transport->closed = false;
	transport->queue_frozen = false;
	return 0;
}

int mitee_msgq_transport_set_state(struct mitee_msgq_transport *transport, u32 state)
{
	int ret = 0;

	if (!transport || state < 1 || state > 3)
		return -EINVAL;
	mutex_lock(&transport->send_lock);
	if (READ_ONCE(transport->closed))
		ret = -ESHUTDOWN;
	else if (state < transport->vm_state)
		ret = -EINVAL;
	else
		WRITE_ONCE(transport->vm_state, state);
	mutex_unlock(&transport->send_lock);
	return ret;
}

static void mitee_msgq_transport_stop_locked(struct mitee_msgq_transport *transport,
					    int error)
{
	WRITE_ONCE(transport->closed, true);
	gh_msgq_cancel(transport->msgq_desc);
	WRITE_ONCE(transport->vm_state, 0);
	mitee_msgq_replies_stop(&transport->replies, error);
}

void mitee_msgq_transport_stop(struct mitee_msgq_transport *transport, int error)
{
	if (!transport)
		return;
	/* Cancel outside send_lock to release a sender blocked while holding it. */
	WRITE_ONCE(transport->closed, true);
	gh_msgq_cancel(transport->msgq_desc);
	mitee_msgq_replies_stop(&transport->replies, error);
	mutex_lock(&transport->send_lock);
	mitee_msgq_transport_stop_locked(transport, error);
	mutex_unlock(&transport->send_lock);
}

int mitee_msgq_round_trip_call(struct mitee_msgq_transport *transport,
			      union mitee_call_args *args)
{
	u8 packet[MITEE_MSGQ_CALL_SIZE];
	bool fast, serialized;
	int ret = 0;

	if (!transport || !args)
		return -EINVAL;
	fast = !(args->words[0] & BIT_ULL(31));
	serialized = fast && args->words[0] != 10 && args->words[0] != 11 &&
		args->words[0] != MITEE_CMD_REGISTER_QUEUE;
	if (serialized)
		mutex_lock(&transport->fast_lock);
	mutex_lock(&transport->send_lock);
	if (READ_ONCE(transport->closed)) {
		ret = -ESHUTDOWN;
		goto unlock;
	}
	/* Stock local commands precede the state gate and do not send packets. */
	switch (args->words[0]) {
	case 10:
		args->words[0] = transport->static_pa;
		args->words[1] = MITEE_MSGQ_STATIC_SIZE;
		args->words[2] = 1;
		goto unlock;
	case 11:
		args->words[0] = transport->static_pa + MITEE_MSGQ_STATIC_SIZE;
		args->words[1] = transport->static_size - MITEE_MSGQ_STATIC_SIZE;
		goto unlock;
	case MITEE_CMD_REGISTER_QUEUE:
		if (transport->queue_frozen) {
			ret = -EBUSY;
			goto unlock;
		}
		transport->queue_pa = args->words[1];
		transport->queue_size = args->words[2];
		goto unlock;
	}
	if (transport->vm_state < 2) {
		ret = -EAGAIN;
		goto unlock;
	}
	ret = mitee_msgq_pack_call(packet, sizeof(packet), args);
	if (ret)
		goto unlock;
	ret = gh_msgq_send(transport->msgq_desc, packet, sizeof(packet), 0);
	if (ret) {
		/* Without reply IDs a failed send cannot safely share a live channel. */
		mitee_msgq_transport_stop_locked(transport, ret);
		goto unlock;
	}
	mutex_unlock(&transport->send_lock);
	ret = mitee_msgq_replies_wait(&transport->replies,
		fast ? MITEE_MSGQ_FASTCALL_REPLY : MITEE_MSGQ_REPLY, args);
	if (serialized)
		mutex_unlock(&transport->fast_lock);
	return ret;
unlock:
	mutex_unlock(&transport->send_lock);
	if (serialized)
		mutex_unlock(&transport->fast_lock);
	return ret;
}

int mitee_msgq_transport_receive(struct mitee_msgq_transport *transport,
				 const void *buffer, size_t size)
{
	union mitee_call_args args;
	enum mitee_msgq_type type;
	int ret;

	if (!transport)
		return -EINVAL;
	if (READ_ONCE(transport->closed))
		return -ESHUTDOWN;
	if (READ_ONCE(transport->vm_state) < 2)
		return -EAGAIN;
	ret = mitee_msgq_unpack_reply(buffer, size, &type, &args);
	if (ret)
		return ret;
	return mitee_msgq_replies_push(&transport->replies, type, &args);
}

int mitee_msgq_transport_send_control(struct mitee_msgq_transport *transport,
				     void *buffer, size_t size)
{
	int ret;

	if (!transport || !buffer ||
	    (size != MITEE_MSGQ_HEADER_SIZE && size != MITEE_MSGQ_CALL_SIZE))
		return -EINVAL;
	mutex_lock(&transport->send_lock);
	if (READ_ONCE(transport->closed)) {
		ret = -ESHUTDOWN;
	} else {
		ret = gh_msgq_send(transport->msgq_desc, buffer, size, 0);
		if (ret)
			mitee_msgq_transport_stop_locked(transport, ret);
	}
	mutex_unlock(&transport->send_lock);
	return ret;
}

int mitee_msgq_transport_freeze_queue(struct mitee_msgq_transport *transport,
				     u64 *pa, u64 *size)
{
	u64 end;
	int ret = 0;

	if (!transport || !pa || !size)
		return -EINVAL;
	mutex_lock(&transport->send_lock);
	if (READ_ONCE(transport->closed)) {
		ret = -ESHUTDOWN;
	} else if (!transport->queue_pa || transport->queue_size != MITEE_MSG_QUEUE_SIZE ||
		   check_add_overflow(transport->queue_pa, transport->queue_size - 1, &end)) {
		ret = -EINVAL;
	} else {
		*pa = transport->queue_pa;
		*size = transport->queue_size;
		transport->queue_frozen = true;
	}
	mutex_unlock(&transport->send_lock);
	return ret;
}
