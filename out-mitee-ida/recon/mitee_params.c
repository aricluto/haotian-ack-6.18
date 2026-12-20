// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include "mitee_params.h"
#include "mitee_memory.h"
#include "mitee_tee.h"

void mitee_params_put(struct tee_param *params, u32 count)
{
	u32 i;

	for (i = 0; i < count; i++) {
		if (((u32)(u8)params[i].attr - 5u) <= 2u &&
		    params[i].u.memref.shm)
			tee_shm_put(params[i].u.memref.shm);
	}
}

int mitee_from_params(struct mitee_tee *tee, struct tee_param *params,
		      u32 count, const struct optee_msg_param *src,
		      bool from_rpc)
{
	u32 i;

	if (!count)
		return 0;

	for (i = 0; i < count; i++) {
		u64 raw_attr = src[i].attr;
		u8 attr;
		bool by_handle;
		struct tee_shm *shm = NULL;
		u64 size;
		u64 ref;
		u64 off;

		if (raw_attr > 0xFF)
			goto err;

		attr = (u8)raw_attr;

		if (!from_rpc) {
			u64 expected = params[i].attr;
			struct tee_shm *old;

			if (((u32)(u8)expected - 5u) <= 2u) {
				old = params[i].u.memref.shm;
				if (!old || !(old->flags & TEE_SHM_DYNAMIC))
					expected += 4;
			}
			if ((u64)attr != expected)
				return -EINVAL;
		}

		if (!attr) {
			params[i].attr = 0;
			params[i].u.value.a = 0;
			params[i].u.value.b = 0;
			params[i].u.value.c = 0;
			continue;
		}

		if (attr <= 3) {
			params[i].attr = attr;
			params[i].u.value.a = src[i].u.value.a;
			params[i].u.value.b = src[i].u.value.b;
			params[i].u.value.c = src[i].u.value.c;
			continue;
		}

		by_handle = attr >= 5 && attr <= 7;
		if (!by_handle && (attr < 9 || attr > 11))
			goto err;

		size = src[i].u.fmem.size;
		ref = src[i].u.fmem.global_id;

		if (from_rpc) {
			shm = mitee_memory_get(&tee->memory, ref, by_handle);
			if (IS_ERR(shm))
				goto err;
		} else {
			shm = params[i].u.memref.shm;
			if (IS_ERR(shm))
				return -EINVAL;
			if (by_handle) {
				u64 expected_ref = shm ? shm->sec_world_id :
							~0ULL;

				if (ref != expected_ref)
					return -EINVAL;
			} else if (ref != (u64)(unsigned long)shm) {
				return -EINVAL;
			}
		}

		if (!shm) {
			off = 0;
			goto store;
		}

		if (by_handle) {
			if (shm->offset != src[i].u.fmem.internal_offs)
				goto err_put;
			off = (u64)src[i].u.fmem.offs_low |
			      ((u64)src[i].u.fmem.offs_high << 32);
		} else {
			phys_addr_t pa;
			int ret;

			ret = tee_shm_get_pa(shm, 0, &pa);
			if (ret)
				goto err_put;
			if (src[i].u.value.a < pa)
				goto err_put;
			off = src[i].u.value.a - pa;
		}

		if (off > shm->size)
			goto err_put;
		if (from_rpc && size > shm->size - off)
			goto err_put;

store:
		params[i].attr = by_handle ? attr : (u8)(attr - 4);
		params[i].u.memref.shm_offs = off;
		params[i].u.memref.size = size;
		params[i].u.memref.shm = shm;
		continue;

err_put:
		if (from_rpc) {
			tee_shm_put(shm);
			goto err;
		}
		return -EINVAL;
	}

	return 0;

err:
	if (from_rpc)
		mitee_params_put(params, i);
	return -EINVAL;
}

