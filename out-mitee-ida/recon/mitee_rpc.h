/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_RPC_H
#define _MITEE_RPC_H
#include <linux/completion.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/refcount.h>
#include <linux/types.h>
#include <linux/wait.h>

struct mitee_tee;

struct optee_msg_param_value;
typedef u32 (*mitee_rpc_callback_fn)(void *, void *, u32, void *);
typedef u32 (*mitee_rpc_context_fn)(void *, struct optee_msg_param_value *, void *, u32, void *);

struct mitee_rpc_span {
	void *buffer;
	size_t capacity;
	void *pin;
};

struct mitee_rpc_buffer_ops {
	int (*map)(void *data, u64 a, u64 b, u64 c, u64 d, struct mitee_rpc_span *span);
	void (*release)(void *data, struct mitee_rpc_span *span);
};

struct mitee_rpc_callback {
	struct list_head link;
	mitee_rpc_callback_fn callback;
	mitee_rpc_context_fn context_callback;
	void *data;
	u32 module;
	u32 op;
};

struct mitee_rpc_wait_entry {
	struct list_head link;
	struct completion done;
	u32 key;
	bool unc;
};

struct mitee_rpc_waitqueue {
	struct mutex lock;
	struct list_head entries;
	wait_queue_head_t wait;
	u32 sleepers;
	bool closed;
};

struct mitee_rpc_dispatch {
	struct mutex lock;
	struct list_head list;
	struct mitee_rpc_waitqueue waitqueue;
	const struct mitee_rpc_buffer_ops *ops;
	void *buffer_data;
	bool closed;
	bool async;
};

void mitee_rpc_waitqueue_init(struct mitee_rpc_waitqueue *queue);
void mitee_rpc_waitqueue_cancel(struct mitee_rpc_waitqueue *queue);
void mitee_rpc_waitqueue_close(struct mitee_rpc_waitqueue *queue);
int mitee_rpc_dispatch_init(struct mitee_rpc_dispatch *rpc,
			    const struct mitee_rpc_buffer_ops *ops, void *data);
void mitee_rpc_dispatch_cancel(struct mitee_rpc_dispatch *rpc);
void mitee_rpc_dispatch_close(struct mitee_rpc_dispatch *rpc);
int mitee_rpc_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 op,
		       mitee_rpc_callback_fn callback,
		       mitee_rpc_context_fn context_callback, void *data);
int mitee_rpc_callback_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 op,
				mitee_rpc_callback_fn callback);
int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc, u32 module, u32 op,
					mitee_rpc_context_fn callback, void *data);
int mitee_rpc_callback_unregister(struct mitee_rpc_dispatch *rpc, u32 module, u32 op);
int mitee_rpc_waitqueue_call(struct mitee_rpc_waitqueue *queue, u32 key, bool complete, int *status);
int mitee_rpc_dispatch_call(struct mitee_rpc_dispatch *rpc, void *arg, size_t len);
u32 mitee_rpc_shm_alloc(struct mitee_tee *tee, void *arg);
u32 mitee_rpc_shm_free(struct mitee_tee *tee, void *arg);
int mitee_rpc_invoke(struct mitee_rpc_dispatch *rpc, struct mitee_rpc_callback *cb, void *arg);

#endif
