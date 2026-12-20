/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_RECOVERED_H
#define _MITEE_RECOVERED_H

#include <linux/mutex.h>
#include <linux/types.h>
#include "mitee_msg.h"

#define MITEE_MSG_QUEUE_DESC_SIZE 4096U
#define MITEE_MSG_TX_DESC_OFFSET 2048U
#define MITEE_MSG_RINGBUF_SIZE 4096U
#define MITEE_MSG_QUEUE_SIZE 12288U
#define MITEE_MSG_QUEUE_SLOTS 16U
#define MITEE_CMD_REGISTER_QUEUE 12U
#define MITEE_CMD_NOTIFY 13U

/* Stock transport calls exchange five 64-bit words in place. */
union mitee_call_args {
	u64 words[5];
};
typedef int (*mitee_call_fn)(union mitee_call_args *args);

struct mitee_msg_ringbuf {
	struct mutex lock;
	struct shm_mem_desc *desc;
	struct shm_mem_msg *buf;
};
struct mitee_msg_queue {
	u64 pa;
	u32 queue_size;
	u32 ringbuf_size;
	struct mitee_msg_ringbuf tx_buf;
	struct mitee_msg_ringbuf rx_buf;
};

int mitee_msg_queue_init(struct mitee_msg_queue *queue);
int mitee_msg_queue_deinit(struct mitee_msg_queue *queue);
int mitee_msg_queue_register(struct mitee_msg_queue *queue, mitee_call_fn call);
void mitee_smc_notify_init(mitee_call_fn call);
u32 mitee_smc_notify_connect(u8 module_id, u32 magic);
int mitee_smc_notify_signal(u8 module_id, u32 token, u8 challenge);
int mitee_smc_notify_data(u8 module_id, u32 token, const void *data, u16 size);
#endif
