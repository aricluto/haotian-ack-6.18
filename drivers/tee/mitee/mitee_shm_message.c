// SPDX-License-Identifier: GPL-2.0-only
/* Stock mitee_worker: packed arguments and the two shared-memory rings. */
#include <linux/build_bug.h>
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/unaligned.h>
#include "mitee_shm_message.h"

static bool mitee_shm_type(u32 type)
{
	return type == MITEE_REE_REQUEST || type == MITEE_REE_RESPONSE ||
	       type == MITEE_RPC_REQUEST || type == MITEE_RPC_RESUME;
}

int mitee_shm_pack(struct shm_mem_msg *frame, u32 id, u32 type,
		   const struct optee_msg_arg *arg, size_t capacity)
{
	struct timespec64 now;
	size_t size;

	static_assert(sizeof(*frame) == 256);
	static_assert(offsetof(struct shm_mem_msg, cmd) == 20);
	static_assert(offsetof(struct shm_mem_msg, timestamp) == 244);
	static_assert(sizeof(struct optee_msg_param) == 32);
	if (!frame || !arg || !mitee_shm_type(type) ||
	    capacity < sizeof(*arg) || arg->num_params > MITEE_SHM_MAX_PARAMS)
		return -EINVAL;
	size = OPTEE_MSG_GET_ARG_SIZE(arg->num_params);
	if (size > capacity)
		return -EMSGSIZE;
	memset(frame, 0, sizeof(*frame));
	put_unaligned_le32(MITEE_SHM_MSG_MAGIC, &frame->magic);
	put_unaligned_le32(MITEE_SHM_MSG_VER_1, &frame->version);
	put_unaligned_le32(id, &frame->msg_id);
	put_unaligned_le32(type, &frame->msg_type);
	/* Haotian's ARM64 wire arguments use native little-endian fields. */
	memcpy((u8 *)frame + offsetof(struct shm_mem_msg, cmd), arg, size);
	ktime_get_real_ts64(&now);
	put_unaligned_le64(now.tv_sec, &frame->timestamp);
	return 0;
}

int mitee_shm_unpack(const struct shm_mem_msg *frame, u32 *id, u32 *type,
		     struct optee_msg_arg *arg, size_t capacity)
{
	u32 count, frame_id, frame_type;
	size_t size;

	if (!frame || !id || !type || !arg || capacity < sizeof(*arg))
		return -EINVAL;
	frame_id = get_unaligned_le32(&frame->msg_id);
	frame_type = get_unaligned_le32(&frame->msg_type);
	count = get_unaligned_le32(&frame->num_params);
	if (get_unaligned_le32(&frame->magic) != MITEE_SHM_MSG_MAGIC ||
	    get_unaligned_le32(&frame->version) != MITEE_SHM_MSG_VER_1 ||
	    !mitee_shm_type(frame_type) || count > MITEE_SHM_MAX_PARAMS)
		return -EPROTO;
	size = OPTEE_MSG_GET_ARG_SIZE(count);
	if (size > capacity)
		return -EMSGSIZE;
	memcpy(arg, (const u8 *)frame + offsetof(struct shm_mem_msg, cmd), size);
	*id = frame_id;
	*type = frame_type;
	return 0;
}

static int mitee_shm_indices(struct mitee_msg_ringbuf *ring, u64 *head, u64 *tail)
{
	if (READ_ONCE(ring->desc->size) != MITEE_MSG_QUEUE_SLOTS)
		return -EPROTO;
	/* Acquire the peer publication before touching slots or reusing them. */
	*head = smp_load_acquire(&ring->desc->head);
	/* The peer releases tail only after finishing with its consumed slot. */
	*tail = smp_load_acquire(&ring->desc->tail);
	if (*head >= MITEE_MSG_QUEUE_SLOTS || *tail >= MITEE_MSG_QUEUE_SLOTS)
		return -EPROTO;
	return 0;
}

int mitee_shm_enqueue(struct mitee_msg_ringbuf *ring,
		      const struct shm_mem_msg *frame)
{
	u64 head, tail, next;
	int ret;

	if (!ring || !ring->desc || !ring->buf || !frame)
		return -EINVAL;
	mutex_lock(&ring->lock);
	ret = mitee_shm_indices(ring, &head, &tail);
	if (ret)
		goto out;
	next = (head + 1) % MITEE_MSG_QUEUE_SLOTS;
	if (next == tail) {
		ret = -EBUSY;
		goto out;
	}
	memcpy(&ring->buf[head], frame, sizeof(*frame));
	/* Publish all slot bytes before the peer observes the new head. */
	smp_store_release(&ring->desc->head, next);
out:
	mutex_unlock(&ring->lock);
	return ret;
}

int mitee_shm_dequeue(struct mitee_msg_ringbuf *ring, struct shm_mem_msg *frame)
{
	u64 head, tail;
	int ret;

	if (!ring || !ring->desc || !ring->buf || !frame)
		return -EINVAL;
	mutex_lock(&ring->lock);
	ret = mitee_shm_indices(ring, &head, &tail);
	if (ret)
		goto out;
	if (head == tail) {
		ret = -ENODATA;
		goto out;
	}
	memcpy(frame, &ring->buf[tail], sizeof(*frame));
	memset(&ring->buf[tail], 0, sizeof(*frame));
	/* Finish copying/clearing before permitting the peer to reuse the slot. */
	smp_store_release(&ring->desc->tail, (tail + 1) % MITEE_MSG_QUEUE_SLOTS);
out:
	mutex_unlock(&ring->lock);
	return ret;
}
