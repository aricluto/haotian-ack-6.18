// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include "mitee_rpc.h"
#include "mitee_yield.h"
#include "mitee_tee.h"
#include "mitee_shm.h"

extern int mitee_buffer_resolve(void *data, u64 id, u64 addr, u64 size, u64 attr,
				struct mitee_rpc_span *span);
extern void mitee_buffer_release(void *data, struct mitee_rpc_span *span);
extern int mitee_tee_rpc(void *data, struct optee_msg_arg *arg, size_t len);
extern void mitee_tee_rpc_cancel(void *data);

const struct mitee_rpc_buffer_ops mitee_tee_buffer_ops = {
	.map = mitee_buffer_resolve,
	.release = mitee_buffer_release,
};

const struct mitee_yield_ops mitee_tee_yield_ops = {
	.call = mitee_tee_rpc,
	.cancel_rpc = mitee_tee_rpc_cancel,
};

