/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_SMC_NOTIFY_H
#define _MITEE_SMC_NOTIFY_H
#include <linux/types.h>
#include "mitee_call.h"

void mitee_smc_notify_init(mitee_call_fn fn);
u32 mitee_smc_notify_connect(u8 module_id, u32 magic_num);
int mitee_smc_notify_signal(u8 module_id, u32 token, u8 challenge);
int mitee_smc_notify_data(u8 module_id, u32 token, const void *src, u16 data_size);

#endif
