/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_SHM_H
#define _MITEE_SHM_H
#include <linux/tee_core.h>
#include <linux/types.h>
#include "mitee_msg_queue.h"

struct optee_msg_arg {
	u32 cmd;
	u32 func;
	u32 session;
	u32 cancel_id;
	u32 pad;
	u32 ret;
	u32 ret_origin;
	u32 num_params;
	u8 params[];
};

struct mitee_shm_pool {
	struct tee_shm_pool base;
	struct tee_shm_pool *private_pool;
	struct tee_shm_pool *public_pool;
	int (*track)(void *data, struct tee_shm *shm);
	void (*untrack)(void *data, struct tee_shm *shm);
	void *data;
};

struct tee_shm_pool *mitee_shm_pool_create(u64 base, u64 size, void **mapping);
void mitee_shm_pool_set_tracker(struct tee_shm_pool *pool,
				int (*track)(void *data, struct tee_shm *shm),
				void (*untrack)(void *data, struct tee_shm *shm),
				void *data);
int mitee_shm_pool_alloc(struct tee_shm_pool *pool, struct tee_shm *shm,
			 size_t size, size_t align);
void mitee_shm_pool_free(struct tee_shm_pool *pool, struct tee_shm *shm);
void mitee_shm_pool_destroy(struct tee_shm_pool *pool);

int mitee_shm_pack(struct shm_mem_msg *dest, u32 a2, u32 a3,
		   const struct optee_msg_arg *src, size_t len);
int mitee_shm_unpack(const struct shm_mem_msg *msg, u32 *a2, u32 *a3,
		     struct optee_msg_arg *dest, size_t len);
int mitee_shm_enqueue(struct mitee_msg_ringbuf *ring,
		      const struct shm_mem_msg *msg);
int mitee_shm_dequeue(struct mitee_msg_ringbuf *ring,
		      struct shm_mem_msg *msg);

#endif
