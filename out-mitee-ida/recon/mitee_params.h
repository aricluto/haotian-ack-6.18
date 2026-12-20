/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_PARAMS_H
#define _MITEE_PARAMS_H

#include <linux/tee_core.h>
#include <linux/types.h>

struct mitee_tee;
struct optee_msg_arg;

struct optee_msg_param_tmem {
	u64 arg;
	u64 size;
	u64 shm_ref;
};

struct optee_msg_param_rmem {
	u64 ksum;
	u64 size;
	u64 shm_ref;
};

struct optee_msg_param_fmem {
	u32 offs_low;
	u16 offs_high;
	u16 internal_offs;
	u64 size;
	u64 global_id;
};

struct optee_msg_param_value {
	u64 a;
	u64 b;
	u64 c;
};

struct optee_msg_param {
	u64 attr;
	union {
		struct optee_msg_param_tmem tmem;
		struct optee_msg_param_rmem rmem;
		struct optee_msg_param_fmem fmem;
		struct optee_msg_param_value value;
		u8 octets[24];
	} u;
};

int mitee_from_params(struct mitee_tee *tee, struct tee_param *params,
		      u32 count, const struct optee_msg_param *src,
		      bool from_rpc);
void mitee_params_put(struct tee_param *params, u32 count);
u32 mitee_rpc_i2c(struct mitee_tee *tee, struct optee_msg_arg *arg);

#endif
