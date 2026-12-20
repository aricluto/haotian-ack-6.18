// SPDX-License-Identifier: GPL-2.0-only
/* Layout recovered from haotian mitee_dlkm; see README.md. */
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/gfp.h>
#include <linux/mm.h>
#include <linux/string.h>
#include <asm/io.h>
#include "mitee_recovered.h"

int mitee_msg_queue_init(struct mitee_msg_queue *queue)
{
	void *va;

	if (!queue)
		return -EINVAL;
	static_assert(sizeof(struct shm_mem_msg) == 256);
	static_assert(offsetof(struct shm_mem_desc, size) == 16);
	va = alloc_pages_exact(MITEE_MSG_QUEUE_SIZE, GFP_KERNEL | __GFP_ZERO);
	if (!va)
		return -ENOMEM;

	queue->pa = virt_to_phys(va);
	queue->queue_size = MITEE_MSG_QUEUE_SIZE;
	queue->ringbuf_size = MITEE_MSG_RINGBUF_SIZE;
	mutex_init(&queue->rx_buf.lock);
	queue->rx_buf.desc = va;
	queue->rx_buf.buf = va + MITEE_MSG_QUEUE_DESC_SIZE;
	queue->rx_buf.desc->size = MITEE_MSG_QUEUE_SLOTS;
	mutex_init(&queue->tx_buf.lock);
	queue->tx_buf.desc = va + MITEE_MSG_TX_DESC_OFFSET;
	queue->tx_buf.buf = va + MITEE_MSG_QUEUE_DESC_SIZE + MITEE_MSG_RINGBUF_SIZE;
	queue->tx_buf.desc->size = MITEE_MSG_QUEUE_SLOTS;
	return 0;
}

int mitee_msg_queue_deinit(struct mitee_msg_queue *queue)
{
	if (!queue)
		return -EINVAL;
	free_pages_exact(phys_to_virt(queue->pa), queue->queue_size);
	mutex_destroy(&queue->rx_buf.lock);
	mutex_destroy(&queue->tx_buf.lock);
	return 0;
}

int mitee_msg_queue_register(struct mitee_msg_queue *queue, mitee_call_fn call)
{
	union mitee_call_args args = { .words = {
		MITEE_CMD_REGISTER_QUEUE, 0, 0, 0, 0,
	} };

	if (!queue || !call)
		return -EINVAL;
	args.words[1] = queue->pa;
	args.words[2] = queue->queue_size;
	return call(&args);
}
