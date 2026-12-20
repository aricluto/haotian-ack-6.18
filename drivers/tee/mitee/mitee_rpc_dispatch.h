/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_RPC_DISPATCH_H
#define _MITEE_RPC_DISPATCH_H

#include <linux/list.h>
#include "mitee_shm_message.h"
#include "mitee_rpc_waitqueue.h"

#define MITEE_RPC_SUCCESS 0U
#define MITEE_RPC_BAD_PARAMETERS 0xffff0006U
#define MITEE_RPC_NOT_SUPPORTED 0xffff000aU
#define MITEE_RPC_OUT_OF_MEMORY 0xffff000cU
#define MITEE_RPC_BUSY 0xffff000dU
#define MITEE_RPC_SHORT_BUFFER 0xffff0010U
#define MITEE_RPC_ORIGIN_COMMS 2U
#define MITEE_RPC_CMD_GET_TIME 3U
#define MITEE_RPC_CMD_WAIT_QUEUE 4U
#define MITEE_RPC_CALLBACK_CALL 3U

typedef u32 (*mitee_rpc_callback_fn)(struct optee_msg_param_value *value,
				     void *buffer, u32 size, u32 *size_out);

typedef u32 (*mitee_rpc_context_fn)(void *data,
				   struct optee_msg_param_value *value,
				   void *buffer, u32 size, u32 *size_out);

/* Resolver verifies a live registered cookie, range and permissions, then pins. */
struct mitee_rpc_span {
	void *buffer;
	size_t capacity;
	void *pin;
};

struct mitee_rpc_buffer_ops {
	int (*resolve)(void *data, u64 cookie, u64 pa, u64 size, u64 attr,
		       struct mitee_rpc_span *span);
	void (*release)(void *data, struct mitee_rpc_span *span);
};

struct mitee_rpc_dispatch {
	struct mutex lock; /* Registry, callback invocation and close. */
	struct list_head callbacks;
	struct mitee_rpc_waitqueue waitqueue;
	const struct mitee_rpc_buffer_ops *buffers;
	void *buffer_data;
	bool closed;
	bool cancelled;
};

int mitee_rpc_dispatch_init(struct mitee_rpc_dispatch *rpc,
			    const struct mitee_rpc_buffer_ops *buffers, void *data);
/* Invocation holds lock: callbacks/resolvers must not reenter this registry. */
int mitee_rpc_callback_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 cmd,
				mitee_rpc_callback_fn callback);
/* Same drain/reentry contract; data and callback code must outlive unregister. */
int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc,
					u32 module, u32 cmd,
					mitee_rpc_context_fn callback, void *data);
/* Drains an in-flight callback before returning; owner retains its code until then. */
int mitee_rpc_callback_unregister(struct mitee_rpc_dispatch *rpc, u32 module, u32 cmd);
/* Non-draining cancel_rpc hook; callbacks still require their own wake hook. */
void mitee_rpc_dispatch_cancel(void *data);
/* Once upper callers have drained; no future entrants before freeing context. */
void mitee_rpc_dispatch_close(struct mitee_rpc_dispatch *rpc);
/* Backend for yielding calls; business failures are written to arg->ret. */
int mitee_rpc_dispatch_call(void *data, struct optee_msg_arg *arg, size_t capacity);
#endif
