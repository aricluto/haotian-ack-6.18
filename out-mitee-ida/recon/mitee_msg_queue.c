// SPDX-License-Identifier: GPL-2.0-only
#include <linux/errno.h>
#include <linux/gfp.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/types.h>
#include "mitee_call.h"
#include "mitee_msg_queue.h"

#define MITEE_MSG_QUEUE_SIZE 12288
#define MITEE_MSG_RINGBUF_SIZE 4096
#define MITEE_MSG_TX_DESC_OFFSET 2048
#define MITEE_MSG_QUEUE_DESC_SIZE 4096

int mitee_msg_queue_init(struct mitee_msg_queue *queue)
{
	void *va;

	if (!queue)
		return -EINVAL;
	va = alloc_pages_exact(MITEE_MSG_QUEUE_SIZE, GFP_KERNEL | __GFP_ZERO);
	if (!va)
		return -ENOMEM;
	queue->pa = virt_to_phys(va);
	queue->queue_size = MITEE_MSG_QUEUE_SIZE;
	queue->ringbuf_size = MITEE_MSG_RINGBUF_SIZE;
	mutex_init(&queue->rx_buf.lock);
	queue->rx_buf.desc = (struct shm_mem_desc *)va;
	queue->rx_buf.buf = (struct shm_mem_msg *)((u8 *)va + MITEE_MSG_QUEUE_DESC_SIZE);
	queue->rx_buf.desc->size = MITEE_MSG_RINGBUF_SIZE / sizeof(struct shm_mem_msg);
	mutex_init(&queue->tx_buf.lock);
	queue->tx_buf.desc = (struct shm_mem_desc *)((u8 *)va + MITEE_MSG_TX_DESC_OFFSET);
	queue->tx_buf.buf = (struct shm_mem_msg *)((u8 *)va + MITEE_MSG_QUEUE_DESC_SIZE + MITEE_MSG_RINGBUF_SIZE);
	queue->tx_buf.desc->size = MITEE_MSG_RINGBUF_SIZE / sizeof(struct shm_mem_msg);
	return 0;
}

int mitee_msg_queue_deinit(struct mitee_msg_queue *queue)
{
	if (!queue || !queue->pa || !queue->queue_size)
		return -EINVAL;
	free_pages_exact(phys_to_virt(queue->pa), queue->queue_size);
	queue->pa = 0;
	queue->queue_size = 0;
	queue->ringbuf_size = 0;
	queue->rx_buf.desc = NULL;
	queue->rx_buf.buf = NULL;
	queue->tx_buf.desc = NULL;
	queue->tx_buf.buf = NULL;
	return 0;
}

int mitee_msg_queue_register(struct mitee_msg_queue *queue, mitee_call_fn fn)
{
	union mitee_call_args args = {};

	if (!queue || !fn)
		return -EINVAL;
	args.keys[0] = 12;
	args.keys[1] = queue->pa;
	args.keys[2] = queue->queue_size;
	return fn(&args);
}

