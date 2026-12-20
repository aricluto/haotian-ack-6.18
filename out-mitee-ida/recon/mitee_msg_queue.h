/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSG_QUEUE_H
#define _MITEE_MSG_QUEUE_H
#include <linux/mutex.h>
#include <linux/types.h>
#include "mitee_call.h"

struct shm_mem_desc {
	volatile u64 head;
	volatile u64 tail;
	volatile u64 size;
};

struct shm_mem_msg {
	u32 magic;
	u32 version;
	u32 rsv0;
	u32 x_report_sz;
	u32 mi_xfer_end;
	u32 ad3;
	u32 func;
	u32 opped;
	u32 cancel_id;
	u32 pad;
	u32 ret;
	u32 ret_origin;
	u32 ontext_cpy_low;
	u32 _high;
	u32 reserved[47];
	u64 timestamp;
	u32 reserved2;
} __packed;

struct mitee_msg_ringbuf {
	struct mutex lock;
	struct shm_mem_desc *desc;
	struct shm_mem_msg *buf;
};

struct mitee_msg_queue {
	phys_addr_t pa;
	u32 queue_size;
	u32 ringbuf_size;
	struct mitee_msg_ringbuf tx_buf;
	struct mitee_msg_ringbuf rx_buf;
};

int mitee_msg_queue_init(struct mitee_msg_queue *queue);
int mitee_msg_queue_deinit(struct mitee_msg_queue *queue);
int mitee_msg_queue_register(struct mitee_msg_queue *queue, mitee_call_fn fn);

#endif
