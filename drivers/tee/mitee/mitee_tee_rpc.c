// SPDX-License-Identifier: GPL-2.0-only
/* Haotian worker 0x4254 handles SHM 6/7 before RPC switch 0x7138. */
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/vmalloc.h>
#include "mitee_tee.h"

static struct tee_shm *mitee_rpc_alloc_local(struct mitee_tee *tee, size_t size, u32 type)
{
	struct tee_context *ctx;
	struct tee_shm *shm;

	/* Allocation is local to the reserved pool, with no yielding TEE call.
	 * The returned SHM pins this context after its temporary open is closed.
	 */
	ctx = teedev_open(tee->client);
	if (IS_ERR(ctx))
		return ERR_CAST(ctx);
	shm = type == 1 ? tee_shm_alloc_priv_buf(ctx, size) :
			 tee_shm_alloc_kernel_buf(ctx, size);
	teedev_close_context(ctx);
	return shm;
}

static u32 mitee_rpc_shm_alloc(struct mitee_tee *tee, struct optee_msg_arg *arg)
{
	struct tee_shm *shm;
	phys_addr_t pa;
	u64 type, size;
	int ret;

	if (arg->num_params != 1 ||
	    arg->params[0].attr != OPTEE_MSG_ATTR_TYPE_VALUE_INPUT)
		return MITEE_RPC_BAD_PARAMETERS;
	type = arg->params[0].u.value.a;
	size = arg->params[0].u.value.b;
	if (type > 2 || !size || size > SIZE_MAX)
		return MITEE_RPC_BAD_PARAMETERS;
	dev_dbg(tee->dev, "RPC SHM_ALLOC type=%llu size=%llu\n", type, size);
	shm = type ? mitee_rpc_alloc_local(tee, size, type) : mitee_supp_shm_alloc(tee, size);
	if (IS_ERR(shm))
		return PTR_ERR(shm) == -EINVAL ? MITEE_RPC_BAD_PARAMETERS : MITEE_RPC_OUT_OF_MEMORY;
	/* These RPC cookies describe static pool memory, never a registered
	 * buffer or an address returned directly by the supplicant.
	 */
	ret = tee_shm_get_pa(shm, 0, &pa);
	if (!ret && ((shm->flags & TEE_SHM_POOL) == 0 || tee_shm_is_dynamic(shm) ||
		     tee_shm_get_size(shm) < size))
		ret = -EINVAL;
	if (!ret)
		ret = mitee_memory_rpc_add(&tee->memory, shm, type);
	if (ret) {
		/* Do not ask the supplicant to free an unvalidated/repeated ID: it
		 * could belong to an earlier allocation still in use by the peer.
		 */
		tee_shm_put(shm);
		return MITEE_RPC_BAD_PARAMETERS;
	}
	arg->params[0] = (struct optee_msg_param) {
		.attr = OPTEE_MSG_ATTR_TYPE_TMEM_OUTPUT,
		.u.tmem = {
			.buf_ptr = pa,
			.size = tee_shm_get_size(shm),
			.shm_ref = (unsigned long)shm,
		},
	};
	return MITEE_RPC_SUCCESS;
}

static u32 mitee_rpc_shm_free(struct mitee_tee *tee, struct optee_msg_arg *arg)
{
	struct tee_shm *shm;
	u64 type;
	u32 ret;

	if (arg->num_params != 1 ||
	    arg->params[0].attr != OPTEE_MSG_ATTR_TYPE_VALUE_INPUT)
		return MITEE_RPC_BAD_PARAMETERS;
	type = arg->params[0].u.value.a;
	if (type > 2)
		return MITEE_RPC_BAD_PARAMETERS;
	shm = mitee_memory_rpc_take(&tee->memory, arg->params[0].u.value.b, type);
	if (IS_ERR(shm))
		return MITEE_RPC_BAD_PARAMETERS;
	if (!type) {
		ret = mitee_supp_shm_free(tee, shm);
		dev_dbg(tee->dev, "RPC SHM_FREE type=0 supp_ret=%#x\n", ret);
	} else {
		tee_shm_put(shm);
	}
	/* The peer's reference was consumed once. As in stock, a supplicant
	 * cleanup failure must not make the peer retry an already freed cookie.
	 */
	return MITEE_RPC_SUCCESS;
}

static u32 mitee_rpc_i2c(struct mitee_tee *tee, struct optee_msg_arg *arg)
{
	struct tee_param params[4] = {};
	struct i2c_adapter *adapter;
	struct tee_shm *shm;
	struct i2c_msg msg = {};
	void *mapping = NULL, *buffer;
	u32 result = MITEE_RPC_BAD_PARAMETERS;
	int ret;

	if (arg->num_params != 4 ||
	    arg->params[0].attr != OPTEE_MSG_ATTR_TYPE_VALUE_INPUT ||
	    arg->params[1].attr != OPTEE_MSG_ATTR_TYPE_VALUE_INPUT ||
	    arg->params[2].attr != OPTEE_MSG_ATTR_TYPE_RMEM_INOUT ||
	    arg->params[3].attr != OPTEE_MSG_ATTR_TYPE_VALUE_OUTPUT ||
	    mitee_from_params(tee, params, 4, arg->params, true))
		return result;
	shm = params[2].u.memref.shm;
	if (!shm || params[0].u.value.a > 1 || params[0].u.value.b > INT_MAX ||
	    params[1].u.value.a & ~1ULL || !params[2].u.memref.size ||
	    params[2].u.memref.size > U16_MAX ||
	    params[0].u.value.c > (params[1].u.value.a ? 0x3ff : 0x7f))
		goto put;
	adapter = i2c_get_adapter(params[0].u.value.b);
	if (!adapter) {
		result = MITEE_RPC_NOT_SUPPORTED;
		goto put;
	}
	if (params[1].u.value.a) {
		if (!i2c_check_functionality(adapter, I2C_FUNC_10BIT_ADDR)) {
			result = MITEE_RPC_NOT_SUPPORTED;
			goto adapter_put;
		}
		msg.flags |= I2C_M_TEN;
	}
	if (!params[0].u.value.a)
		msg.flags |= I2C_M_RD;
	msg.addr = params[0].u.value.c;
	msg.len = params[2].u.memref.size;
	if (tee_shm_is_dynamic(shm)) {
		mapping = vmap(shm->pages, shm->num_pages, VM_MAP, PAGE_KERNEL);
		if (!mapping) {
			result = MITEE_RPC_OUT_OF_MEMORY;
			goto adapter_put;
		}
		buffer = (char *)mapping + shm->offset + params[2].u.memref.shm_offs;
	} else {
		buffer = tee_shm_get_va(shm, params[2].u.memref.shm_offs);
		if (IS_ERR(buffer))
			goto adapter_put;
	}
	msg.buf = buffer;
	ret = i2c_transfer(adapter, &msg, 1);
	result = ret == 1 ? MITEE_RPC_SUCCESS : MITEE_COMMUNICATION;
	if (ret == 1) {
		arg->params[3].u.value.a = msg.len;
		arg->params[3].u.value.b = 0;
		arg->params[3].u.value.c = 0;
	}
	if (mapping)
		vunmap(mapping);
adapter_put:
	i2c_put_adapter(adapter);
put:
	mitee_params_put(params, 4);
	return result;
}

static int mitee_tee_rpc(void *data, struct optee_msg_arg *arg, size_t capacity)
{
	struct mitee_tee *tee = data;
	struct tee_param params[MITEE_SHM_MAX_PARAMS] = {};
	u32 n;
	long ret;

	if (!arg || capacity < sizeof(*arg) || arg->num_params > MITEE_SHM_MAX_PARAMS ||
	    OPTEE_MSG_GET_ARG_SIZE(arg->num_params) > capacity)
		return -EINVAL;
	dev_dbg(tee->dev, "RPC begin cmd=%u params=%u\n", arg->cmd, arg->num_params);
	arg->ret_origin = MITEE_ORIGIN_COMMS;
	if (READ_ONCE(tee->rpc_cancelled)) {
		arg->ret = MITEE_COMMUNICATION;
		return 0;
	}
	switch (arg->cmd) {
	case 6:
		arg->ret = mitee_rpc_shm_alloc(tee, arg);
		break;
	case 7:
		arg->ret = mitee_rpc_shm_free(tee, arg);
		break;
	case MITEE_RPC_CMD_GET_TIME:
	case MITEE_RPC_CMD_WAIT_QUEUE:
	case 90:
		ret = mitee_rpc_dispatch_call(&tee->rpc, arg, capacity);
		if (ret)
			return ret;
		break;
	case 5:
		if (arg->num_params != 1 ||
		    arg->params[0].attr != OPTEE_MSG_ATTR_TYPE_VALUE_INPUT ||
		    arg->params[0].u.value.a > U32_MAX) {
			arg->ret = MITEE_RPC_BAD_PARAMETERS;
			break;
		}
		ret = wait_event_interruptible_timeout(tee->rpc_wait,
						       READ_ONCE(tee->rpc_cancelled),
			msecs_to_jiffies(arg->params[0].u.value.a));
		arg->ret = ret || READ_ONCE(tee->rpc_cancelled) ?
			MITEE_COMMUNICATION : MITEE_RPC_SUCCESS;
		break;
	case 20:
		/* Stock benchmark accepts arbitrary peer physical addresses. Not enabled. */
		arg->ret = MITEE_RPC_NOT_SUPPORTED;
		break;
	case 21:
		arg->ret = mitee_rpc_i2c(tee, arg);
		break;
	default:
		if (mitee_from_params(tee, params, arg->num_params, arg->params, true)) {
			arg->ret = MITEE_RPC_BAD_PARAMETERS;
			break;
		}
		arg->ret = mitee_supp_request(&tee->supp, arg->cmd, arg->num_params, params);
		/* Supplicant updates values/sizes only, never peer cookies or offsets.
		 * Preserve SHORT_BUFFER sizes even when they exceed the backing.
		 */
		for (n = 0; n < arg->num_params; n++) {
			u64 type = params[n].attr;

			if (type == TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT ||
			    type == TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT)
				memcpy(&arg->params[n].u.value, &params[n].u.value,
				       sizeof(params[n].u.value));
			else if (type == TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT ||
				 type == TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT)
				arg->params[n].u.tmem.size = params[n].u.memref.size;
		}
		mitee_params_put(params, arg->num_params);
		break;
	}
	dev_dbg(tee->dev, "RPC end cmd=%u params=%u ret=%#x\n",
		arg->cmd, arg->num_params, arg->ret);
	return 0;
}

static void mitee_tee_rpc_cancel(void *data)
{
	struct mitee_tee *tee = data;

	WRITE_ONCE(tee->rpc_cancelled, true);
	wake_up_all(&tee->rpc_wait);
	mitee_supp_cancel(&tee->supp);
	if (tee->tui)
		mitee_tui_device_cancel(tee->tui);
	mitee_rpc_dispatch_cancel(&tee->rpc);
}

const struct mitee_yield_ops mitee_tee_yield_ops = {
	.rpc = mitee_tee_rpc,
	.cancel_rpc = mitee_tee_rpc_cancel,
};
