/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_SHM_MESSAGE_H
#define _MITEE_SHM_MESSAGE_H

#include "mitee_recovered.h"

#define MITEE_SHM_MAX_PARAMS 6U
#define MITEE_SHM_ARG_SIZE OPTEE_MSG_GET_ARG_SIZE(MITEE_SHM_MAX_PARAMS)

/* The packed wire argument starts at byte 20; decode into aligned storage. */
union mitee_shm_arg {
	u64 alignment;
	u8 bytes[MITEE_SHM_ARG_SIZE];
};

int mitee_shm_pack(struct shm_mem_msg *frame, u32 id, u32 type,
		   const struct optee_msg_arg *arg, size_t capacity);
int mitee_shm_unpack(const struct shm_mem_msg *frame, u32 *id, u32 *type,
		     struct optee_msg_arg *arg, size_t capacity);
/* Caller owns/pins the backing; one empty slot, 15 usable entries. */
int mitee_shm_enqueue(struct mitee_msg_ringbuf *ring,
		      const struct shm_mem_msg *frame);
int mitee_shm_dequeue(struct mitee_msg_ringbuf *ring, struct shm_mem_msg *frame);
#endif
