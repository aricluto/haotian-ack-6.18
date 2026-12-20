// SPDX-License-Identifier: GPL-2.0-only
/* Recovered from stock callback registry 0x7008 and optee_rpc_cmd 0x7138. */
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/slab.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include "mitee_rpc_dispatch.h"

struct mitee_rpc_callback {
	struct list_head link;
	mitee_rpc_callback_fn callback;
	mitee_rpc_context_fn context_callback;
	void *data;
	u32 module;
	u32 cmd;
};

int mitee_rpc_dispatch_init(struct mitee_rpc_dispatch *rpc,
			    const struct mitee_rpc_buffer_ops *buffers, void *data)
{
	if (!rpc || (buffers && (!buffers->resolve || !buffers->release)))
		return -EINVAL;
	mutex_init(&rpc->lock);
	INIT_LIST_HEAD(&rpc->callbacks);
	mitee_rpc_waitqueue_init(&rpc->waitqueue);
	rpc->buffers = buffers;
	rpc->buffer_data = data;
	rpc->closed = false;
	rpc->cancelled = false;
	return 0;
}

static struct mitee_rpc_callback *mitee_rpc_find(struct mitee_rpc_dispatch *rpc,
						 u32 module, u32 cmd)
{
	struct mitee_rpc_callback *entry;

	list_for_each_entry(entry, &rpc->callbacks, link)
		if (entry->module == module && entry->cmd == cmd)
			return entry;
	return NULL;
}

static int mitee_rpc_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 cmd,
			      mitee_rpc_callback_fn callback,
			      mitee_rpc_context_fn context_callback, void *data)
{
	struct mitee_rpc_callback *entry;
	int ret = 0;

	if (!rpc || (!callback && !context_callback))
		return -EINVAL;
	mutex_lock(&rpc->lock);
	if (rpc->closed || READ_ONCE(rpc->cancelled)) {
		ret = -ESHUTDOWN;
		goto out;
	}
	entry = mitee_rpc_find(rpc, module, cmd);
	if (entry) {
		entry->callback = callback;
		entry->context_callback = context_callback;
		entry->data = data;
		goto out;
	}
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry) {
		ret = -ENOMEM;
		goto out;
	}
	entry->module = module;
	entry->cmd = cmd;
	entry->callback = callback;
	entry->context_callback = context_callback;
	entry->data = data;
	list_add_tail(&entry->link, &rpc->callbacks);
out:
	mutex_unlock(&rpc->lock);
	return ret;
}

int mitee_rpc_callback_register(struct mitee_rpc_dispatch *rpc, u32 module, u32 cmd,
				mitee_rpc_callback_fn callback)
{
	if (!callback)
		return -EINVAL;
	return mitee_rpc_register(rpc, module, cmd, callback, NULL, NULL);
}

int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc,
					u32 module, u32 cmd,
					mitee_rpc_context_fn callback, void *data)
{
	if (!callback)
		return -EINVAL;
	return mitee_rpc_register(rpc, module, cmd, NULL, callback, data);
}

int mitee_rpc_callback_unregister(struct mitee_rpc_dispatch *rpc, u32 module, u32 cmd)
{
	struct mitee_rpc_callback *entry;
	int ret = 0;

	if (!rpc)
		return -EINVAL;
	mutex_lock(&rpc->lock);
	entry = mitee_rpc_find(rpc, module, cmd);
	if (!entry) {
		ret = -ENOENT;
		goto out;
	}
	list_del(&entry->link);
	kfree(entry);
out:
	mutex_unlock(&rpc->lock);
	return ret;
}

void mitee_rpc_dispatch_cancel(void *data)
{
	struct mitee_rpc_dispatch *rpc = data;

	if (!rpc)
		return;
	WRITE_ONCE(rpc->cancelled, true);
	mitee_rpc_waitqueue_cancel(&rpc->waitqueue);
}

void mitee_rpc_dispatch_close(struct mitee_rpc_dispatch *rpc)
{
	struct mitee_rpc_callback *entry, *next;

	if (!rpc)
		return;
	mitee_rpc_dispatch_cancel(rpc);
	mitee_rpc_waitqueue_close(&rpc->waitqueue);
	mutex_lock(&rpc->lock);
	rpc->closed = true;
	list_for_each_entry_safe(entry, next, &rpc->callbacks, link) {
		list_del(&entry->link);
		kfree(entry);
	}
	mutex_unlock(&rpc->lock);
}

static bool mitee_rpc_value(u64 attr)
{
	u64 type = attr & OPTEE_MSG_ATTR_TYPE_MASK;

	return type >= OPTEE_MSG_ATTR_TYPE_VALUE_INPUT &&
	       type <= OPTEE_MSG_ATTR_TYPE_VALUE_INOUT;
}

static u32 mitee_rpc_callback_call(struct mitee_rpc_callback *entry,
				   struct optee_msg_param_value *value,
				   void *buffer, u32 size, u32 *size_out)
{
	if (entry->context_callback)
		return entry->context_callback(entry->data, value, buffer, size, size_out);
	return entry->callback(value, buffer, size, size_out);
}

static u32 mitee_rpc_invoke(struct mitee_rpc_dispatch *rpc,
			    struct mitee_rpc_callback *entry, struct optee_msg_arg *arg)
{
	struct optee_msg_param_value *value;
	struct optee_msg_param_tmem *tmem;
	struct mitee_rpc_span span = {};
	u64 type;
	u32 size_out = 0, ret;

	if (entry->cmd != MITEE_RPC_CALLBACK_CALL)
		return mitee_rpc_callback_call(entry, &arg->params[0].u.value, NULL, 0, NULL);
	if (arg->num_params != 3)
		return MITEE_RPC_BAD_PARAMETERS;
	type = arg->params[1].attr & OPTEE_MSG_ATTR_TYPE_MASK;
	if (type != OPTEE_MSG_ATTR_TYPE_NONE && !mitee_rpc_value(arg->params[1].attr))
		return MITEE_RPC_BAD_PARAMETERS;
	value = type == OPTEE_MSG_ATTR_TYPE_NONE ? NULL : &arg->params[1].u.value;
	type = arg->params[2].attr & OPTEE_MSG_ATTR_TYPE_MASK;
	if (type == OPTEE_MSG_ATTR_TYPE_NONE) {
		ret = mitee_rpc_callback_call(entry, value, NULL, 0, &size_out);
		arg->params[2].u.tmem.size = size_out;
		return ret;
	}
	if (type < OPTEE_MSG_ATTR_TYPE_TMEM_INPUT || type > OPTEE_MSG_ATTR_TYPE_TMEM_INOUT)
		return MITEE_RPC_BAD_PARAMETERS;
	if (!rpc->buffers)
		return MITEE_RPC_NOT_SUPPORTED;
	tmem = &arg->params[2].u.tmem;
	if (tmem->size > U32_MAX)
		return MITEE_RPC_BAD_PARAMETERS;
	/* Never dereference the peer's shm_ref as a kernel pointer. */
	if (rpc->buffers->resolve(rpc->buffer_data, tmem->shm_ref, tmem->buf_ptr,
				  tmem->size, arg->params[2].attr, &span))
		return MITEE_RPC_BAD_PARAMETERS;
	if (!span.buffer || span.capacity < tmem->size) {
		ret = MITEE_RPC_BAD_PARAMETERS;
		goto release;
	}
	ret = mitee_rpc_callback_call(entry, value, span.buffer, tmem->size, &size_out);
	if (!ret && size_out > tmem->size)
		ret = MITEE_RPC_SHORT_BUFFER;
	tmem->size = size_out;
release:
	rpc->buffers->release(rpc->buffer_data, &span);
	return ret;
}

int mitee_rpc_dispatch_call(void *data, struct optee_msg_arg *arg, size_t capacity)
{
	struct mitee_rpc_dispatch *rpc = data;
	struct mitee_rpc_callback *entry;
	struct timespec64 now;

	if (!rpc || !arg || capacity < sizeof(*arg) ||
	    arg->num_params > MITEE_SHM_MAX_PARAMS ||
	    OPTEE_MSG_GET_ARG_SIZE(arg->num_params) > capacity)
		return -EINVAL;
	arg->ret_origin = MITEE_RPC_ORIGIN_COMMS;
	arg->ret = MITEE_RPC_NOT_SUPPORTED;
	if (READ_ONCE(rpc->cancelled))
		return -ESHUTDOWN;
	/* Sleep must not hold the registry mutex needed by another worker. */
	if (arg->cmd == MITEE_RPC_CMD_WAIT_QUEUE) {
		if (arg->num_params != 1 ||
		    (arg->params[0].attr & OPTEE_MSG_ATTR_TYPE_MASK) !=
		    OPTEE_MSG_ATTR_TYPE_VALUE_INPUT || arg->params[0].u.value.a > 1) {
			arg->ret = MITEE_RPC_BAD_PARAMETERS;
			return 0;
		}
		/* Stock compares the full subcommand but truncates the key to u32. */
		return mitee_rpc_waitqueue_call(&rpc->waitqueue,
					      arg->params[0].u.value.b,
					      arg->params[0].u.value.a == 1,
					      &arg->ret);
	}
	mutex_lock(&rpc->lock);
	if (rpc->closed || READ_ONCE(rpc->cancelled)) {
		mutex_unlock(&rpc->lock);
		return -ESHUTDOWN;
	}
	switch (arg->cmd) {
	case MITEE_RPC_CMD_GET_TIME:
		if (arg->num_params != 1 ||
		    (arg->params[0].attr & OPTEE_MSG_ATTR_TYPE_MASK) !=
		    OPTEE_MSG_ATTR_TYPE_VALUE_OUTPUT) {
			arg->ret = MITEE_RPC_BAD_PARAMETERS;
			break;
		}
		ktime_get_real_ts64(&now);
		arg->params[0].u.value.a = now.tv_sec;
		arg->params[0].u.value.b = now.tv_nsec;
		arg->ret = MITEE_RPC_SUCCESS;
		break;
	case OPTEE_MSG_RPC_CMD_CALLBACK:
		if (!arg->num_params || !mitee_rpc_value(arg->params[0].attr)) {
			arg->ret = MITEE_RPC_BAD_PARAMETERS;
			break;
		}
		/* Stock keys use the low 32 bits of value[0].b and value[0].a. */
		entry = mitee_rpc_find(rpc, arg->params[0].u.value.b,
				       arg->params[0].u.value.a);
		if (entry)
			arg->ret = mitee_rpc_invoke(rpc, entry, arg);
		break;
	default:
		break;
	}
	mutex_unlock(&rpc->lock);
	return 0;
}
