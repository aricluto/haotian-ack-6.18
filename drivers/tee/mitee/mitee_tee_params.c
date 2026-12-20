// SPDX-License-Identifier: GPL-2.0-only
/* Haotian 0x0fe4/0x1084 and 0x4594/0x4678; never trust peer pointers. */
#include <linux/errno.h>
#include <linux/limits.h>
#include "mitee_tee.h"

void mitee_params_put(struct tee_param *params, u32 count)
{
	u32 n;

	for (n = 0; n < count; n++)
		if (tee_param_is_memref(params + n) && params[n].u.memref.shm)
			tee_shm_put(params[n].u.memref.shm);
}

int mitee_to_params(struct mitee_tee *tee, struct optee_msg_param *msg,
		    u32 count, const struct tee_param *params)
{
	struct tee_shm *shm;
	phys_addr_t pa;
	u64 type, offset, size;
	u32 n;
	int ret;

	for (n = 0; n < count; n++) {
		type = params[n].attr;
		memset(msg + n, 0, sizeof(*msg));
		if (type == TEE_IOCTL_PARAM_ATTR_TYPE_NONE)
			continue;
		if (type >= TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT &&
		    type <= TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT) {
			msg[n].attr = type;
			memcpy(&msg[n].u.value, &params[n].u.value, sizeof(msg[n].u.value));
			continue;
		}
		if (type < TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT ||
		    type > TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT)
			return -EINVAL;
		shm = params[n].u.memref.shm;
		offset = params[n].u.memref.shm_offs;
		size = params[n].u.memref.size;
		if (shm && (offset > shm->size || size > shm->size - offset))
			return -EINVAL;
		if (shm && tee_shm_is_dynamic(shm)) {
			if (offset >> 48)
				return -EINVAL;
			msg[n].attr = type;
			msg[n].u.fmem.offs_low = offset;
			msg[n].u.fmem.offs_high = offset >> 32;
			msg[n].u.fmem.internal_offs = shm->offset;
			msg[n].u.fmem.global_id = shm->sec_world_id;
			msg[n].u.fmem.size = size;
		} else {
			msg[n].attr = type + 4;
			msg[n].u.tmem.shm_ref = (unsigned long)shm;
			msg[n].u.tmem.size = size;
			if (!shm)
				continue;
			/* Zero length at the end is valid, without get_pa(size). */
			ret = tee_shm_get_pa(shm, 0, &pa);
			if (ret)
				return ret;
			msg[n].u.tmem.buf_ptr = pa + offset;
		}
	}
	return 0;
}

int mitee_from_params(struct mitee_tee *tee, struct tee_param *params, u32 count,
		      const struct optee_msg_param *msg, bool acquire)
{
	struct tee_shm *shm;
	phys_addr_t pa;
	u64 type, offset, cookie, size, expected;
	u32 n;
	bool dynamic;
	int ret;

	for (n = 0; n < count; n++) {
		type = msg[n].attr & OPTEE_MSG_ATTR_TYPE_MASK;
		if (msg[n].attr != type)
			goto bad;
		if (!acquire) {
			expected = params[n].attr;
			if (tee_param_is_memref(params + n) &&
			    (!params[n].u.memref.shm ||
			     !tee_shm_is_dynamic(params[n].u.memref.shm)))
				expected += 4;
			if (type != expected)
				goto bad;
		}
		if (!type) {
			memset(params + n, 0, sizeof(*params));
			continue;
		}
		if (type >= 1 && type <= 3) {
			params[n].attr = type;
			memcpy(&params[n].u.value, &msg[n].u.value, sizeof(params[n].u.value));
			continue;
		}
		dynamic = type >= 5 && type <= 7;
		if (!dynamic && (type < 9 || type > 11))
			goto bad;
		cookie = dynamic ? msg[n].u.fmem.global_id : msg[n].u.tmem.shm_ref;
		size = msg[n].u.tmem.size;
		shm = acquire ? mitee_memory_get(&tee->memory, cookie, dynamic) :
			params[n].u.memref.shm;
		if (IS_ERR(shm))
			goto bad;
		if (!acquire && cookie != (dynamic ? (shm ? shm->sec_world_id : U64_MAX) :
						    (unsigned long)shm))
			goto bad;
		if (!shm) {
			offset = 0;
		} else if (dynamic) {
			if (msg[n].u.fmem.internal_offs != shm->offset)
				goto put_bad;
			offset = msg[n].u.fmem.offs_low | ((u64)msg[n].u.fmem.offs_high << 32);
		} else {
			ret = tee_shm_get_pa(shm, 0, &pa);
			if (ret || msg[n].u.tmem.buf_ptr < pa)
				goto put_bad;
			offset = msg[n].u.tmem.buf_ptr - pa;
		}
		/* Client output may report a larger size for SHORT_BUFFER. */
		if (shm && (offset > shm->size ||
			    (acquire && size > shm->size - offset)))
			goto put_bad;
		params[n].attr = dynamic ? type : type - 4;
		params[n].u.memref.shm = shm;
		params[n].u.memref.shm_offs = offset;
		params[n].u.memref.size = size;
		continue;
put_bad:
		if (acquire && shm)
			tee_shm_put(shm);
bad:
		if (acquire)
			mitee_params_put(params, n);
		return -EINVAL;
	}
	return 0;
}
