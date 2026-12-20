// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/i2c.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include <linux/vmalloc.h>
#include "mitee_params.h"
#include "mitee_shm.h"
#include "mitee_tee.h"

/* GP TEE result codes carried in optee_msg_arg.ret. */
#define MITEE_TEE_ERR_BAD_PARAMETERS	0xFFFF0006u
#define MITEE_TEE_ERR_NOT_SUPPORTED	0xFFFF000Au
#define MITEE_TEE_ERR_OUT_OF_MEMORY	0xFFFF000Cu
#define MITEE_TEE_ERR_COMMUNICATION	0xFFFF000Eu

u32 mitee_rpc_i2c(struct mitee_tee *tee, struct optee_msg_arg *arg)
{
	struct optee_msg_param *in =
		(struct optee_msg_param *)(void *)arg->params;
	struct tee_param params[4] = {};
	struct i2c_adapter *adap;
	struct i2c_msg msg = {};
	struct tee_shm *shm;
	void *vmap_base = NULL;
	void *va;
	u8 *bounce = NULL;
	u64 max_addr;
	u16 flags;
	u32 ret;
	int transferred;

	if (arg->num_params != 4 ||
	    in[0].attr != 1 ||
	    in[1].attr != 1 ||
	    in[2].attr != 7 ||
	    in[3].attr != 2)
		return MITEE_TEE_ERR_BAD_PARAMETERS;

	if (mitee_from_params(tee, params, 4, in, true) != 0)
		return MITEE_TEE_ERR_BAD_PARAMETERS;

	shm = params[2].u.memref.shm;
	if (!shm ||
	    params[0].u.value.a > 1 ||
	    (params[0].u.value.b >> 31) != 0 ||
	    params[1].u.value.a > 1 ||
	    params[2].u.memref.size == 0 ||
	    params[2].u.memref.size >= 0x10000) {
		ret = MITEE_TEE_ERR_BAD_PARAMETERS;
		goto put_params;
	}

	max_addr = params[1].u.value.a ? 1023ULL : 127ULL;
	if (params[0].u.value.c > max_addr) {
		ret = MITEE_TEE_ERR_BAD_PARAMETERS;
		goto put_params;
	}

	adap = i2c_get_adapter((int)params[0].u.value.b);
	if (!adap) {
		ret = MITEE_TEE_ERR_NOT_SUPPORTED;
		goto put_params;
	}

	flags = 0;
	if (params[1].u.value.a) {
		if (!(adap->algo->functionality(adap) &
		      I2C_FUNC_10BIT_ADDR)) {
			ret = MITEE_TEE_ERR_NOT_SUPPORTED;
			goto put_adapter;
		}
		flags |= I2C_M_TEN;
	}
	if (!params[0].u.value.a)
		flags |= I2C_M_RD;

	msg.addr = (u16)params[0].u.value.c;
	msg.flags = flags;
	msg.len = (u16)params[2].u.memref.size;

	if (shm->flags & TEE_SHM_DYNAMIC) {
		u64 total_size, rel_off;

		if (!shm->pages || !shm->num_pages ||
		    shm->num_pages > UINT_MAX ||
		    shm->num_pages > (SIZE_MAX >> PAGE_SHIFT)) {
			ret = MITEE_TEE_ERR_BAD_PARAMETERS;
			goto put_adapter;
		}
		total_size = (u64)shm->num_pages << PAGE_SHIFT;
		rel_off = (u64)shm->offset + params[2].u.memref.shm_offs;
		if (rel_off < (u64)shm->offset ||
		    rel_off > total_size ||
		    msg.len > total_size - rel_off) {
			ret = MITEE_TEE_ERR_BAD_PARAMETERS;
			goto put_adapter;
		}
		vmap_base = vmap(shm->pages,
				 (unsigned int)shm->num_pages,
				 VM_MAP, PAGE_KERNEL);
		if (!vmap_base) {
			ret = MITEE_TEE_ERR_OUT_OF_MEMORY;
			goto put_adapter;
		}
		va = (void *)((u8 *)vmap_base + rel_off);
	} else {
		if (params[2].u.memref.shm_offs > shm->size ||
		    msg.len > shm->size - params[2].u.memref.shm_offs) {
			ret = MITEE_TEE_ERR_BAD_PARAMETERS;
			goto put_adapter;
		}
		va = tee_shm_get_va(shm, params[2].u.memref.shm_offs);
		if (IS_ERR(va)) {
			ret = MITEE_TEE_ERR_BAD_PARAMETERS;
			goto put_adapter;
		}
	}

	bounce = kmalloc(msg.len, GFP_KERNEL);
	if (!bounce) {
		ret = MITEE_TEE_ERR_OUT_OF_MEMORY;
		goto unmap;
	}
	if (!(flags & I2C_M_RD))
		memcpy(bounce, va, msg.len);
	msg.buf = bounce;
	transferred = i2c_transfer(adap, &msg, 1);
	if (transferred == 1) {
		if (flags & I2C_M_RD)
			memcpy(va, bounce, msg.len);
		in[3].u.value.a = msg.len;
		in[3].u.value.b = 0;
		in[3].u.value.c = 0;
		ret = 0;
	} else {
		ret = MITEE_TEE_ERR_COMMUNICATION;
	}
	kfree(bounce);

unmap:
	if (vmap_base)
		vunmap(vmap_base);
put_adapter:
	i2c_put_adapter(adap);
put_params:
	mitee_params_put(params, 4);
	return ret;
}

