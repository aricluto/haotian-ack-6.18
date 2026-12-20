/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TEE_H
#define _MITEE_TEE_H

#include <linux/tee_core.h>
#include <linux/workqueue.h>
#include "mitee_tasks.h"
#include "mitee_rpc_dispatch.h"
#include "mitee_tui_device.h"

#define MITEE_COMMUNICATION 0xffff000eU
#define MITEE_ORIGIN_COMMS 2U

struct mitee_supp {
	struct mutex lock; /* Supplicant connection, queue and request IDs. */
	struct mutex recv_lock; /* Receive ioctl, including the core's user copy. */
	const struct file_operations *core_fops;
	struct tee_shm *recv_shm[MITEE_SHM_MAX_PARAMS];
	u32 recv_count;
	bool receiving;
	struct tee_context *ctx;
	struct list_head requests;
	struct idr ids;
	wait_queue_head_t wait;
	int sync_id;
	int next_id;
	u32 queued;
	bool closed;
};

struct mitee_shm_registry {
	struct mutex lock; /* Live TEE cookies and retained memory grants. */
	struct list_head entries;
	struct list_head pending_vm;
	struct mitee_tee *tee;
	struct workqueue_struct *reclaim_wq;
	bool closed;
};

struct mitee_tee {
	struct device *dev;
	struct mitee_msgq_owner owner;
	struct mitee_tasks tasks;
	struct mitee_rpc_dispatch rpc;
	struct mitee_supp supp;
	struct mitee_shm_registry memory;
	struct tee_shm_pool *pool;
	struct tee_device *client;
	const struct file_operations *client_fops;
	struct tee_device *supplicant;
	struct mitee_tui_device *tui;
	wait_queue_head_t rpc_wait;
	bool rpc_cancelled;
	void *mapping;
	bool ready;
	bool tasks_initialized;
	bool owner_initialized;
	bool rpc_initialized;
	bool memory_initialized;
};

extern const struct tee_desc mitee_client_desc;
extern const struct tee_desc mitee_supp_desc;
extern const struct mitee_yield_ops mitee_tee_yield_ops;
extern const struct mitee_rpc_buffer_ops mitee_tee_buffer_ops;

void mitee_supp_init(struct mitee_supp *supp);
int mitee_supp_device_init(struct mitee_tee *tee);
int mitee_client_device_init(struct mitee_tee *tee);
int mitee_supp_open(struct tee_context *ctx);
void mitee_supp_release(struct tee_context *ctx);
void mitee_supp_cancel(struct mitee_supp *supp);
u32 mitee_supp_request(struct mitee_supp *supp, u32 func, u32 count,
		       struct tee_param *params);
struct tee_shm *mitee_supp_shm_alloc(struct mitee_tee *tee, size_t size);
u32 mitee_supp_shm_free(struct mitee_tee *tee, struct tee_shm *shm);
int mitee_supp_recv(struct tee_context *ctx, u32 *func, u32 *count, struct tee_param *params);
int mitee_supp_send(struct tee_context *ctx, u32 ret, u32 count, struct tee_param *params);

int mitee_memory_init(struct mitee_tee *tee);
struct tee_shm *mitee_memory_alloc_owned(struct tee_context *ctx, size_t size);
int mitee_memory_track(void *data, struct tee_shm *shm);
void mitee_memory_untrack(void *data, struct tee_shm *shm);
int mitee_memory_register(struct tee_context *ctx, struct tee_shm *shm,
			  struct page **pages, size_t count, unsigned long start);
int mitee_memory_unregister(struct tee_context *ctx, struct tee_shm *shm);
u32 mitee_secure_memory_callback(void *data, struct optee_msg_param_value *value,
				 void *buffer, u32 size, u32 *size_out);
int mitee_memory_close(struct mitee_shm_registry *memory);
struct tee_shm *mitee_memory_get(struct mitee_shm_registry *memory, u64 cookie, bool dynamic);
int mitee_memory_rpc_add(struct mitee_shm_registry *memory, struct tee_shm *shm, u32 type);
struct tee_shm *mitee_memory_rpc_take(struct mitee_shm_registry *memory, u64 cookie, u32 type);
int mitee_to_params(struct mitee_tee *tee, struct optee_msg_param *msg,
		    u32 count, const struct tee_param *params);
int mitee_from_params(struct mitee_tee *tee, struct tee_param *params, u32 count,
		      const struct optee_msg_param *msg, bool acquire);
void mitee_params_put(struct tee_param *params, u32 count);
int mitee_tee_call(struct mitee_tee *tee, struct optee_msg_arg *arg, size_t capacity);
#endif
