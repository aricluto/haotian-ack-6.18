// SPDX-License-Identifier: GPL-2.0-only
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/types.h>
#include "mitee_call.h"
#include "mitee_smc_notify.h"

static mitee_call_fn notify_call;

void mitee_smc_notify_init(mitee_call_fn fn)
{
	WRITE_ONCE(notify_call, fn);
}

u32 mitee_smc_notify_connect(u8 module_id, u32 magic_num)
{
	union mitee_call_args args = { 0 };
	mitee_call_fn fn;

	args.keys[0] = 13;
	args.keys[1] = (u64)magic_num |
		       ((u64)module_id << 32) |
		       0x10000000000ULL;
	fn = READ_ONCE(notify_call);
	if (!fn)
		return (u32)-ENODEV;
	{
		int ret = fn(&args);
		if (!ret)
			return (u32)args.keys[0];
		return (u32)ret;
	}
}
EXPORT_SYMBOL_GPL(mitee_smc_notify_connect);

int mitee_smc_notify_signal(u8 module_id, u32 token, u8 challenge)
{
	union mitee_call_args args = { 0 };
	mitee_call_fn fn;

	args.keys[0] = 13;
	args.keys[1] = (u64)token |
		       ((u64)module_id << 32) |
		       0x1020000000000ULL;
	args.keys[2] = challenge;
	fn = READ_ONCE(notify_call);
	if (!fn)
		return -ENODEV;
	return fn(&args);
}
EXPORT_SYMBOL_GPL(mitee_smc_notify_signal);

int mitee_smc_notify_data(u8 module_id, u32 token, const void *src, u16 data_size)
{
	union mitee_call_args args = { 0 };
	mitee_call_fn fn;
	u8 chunk[24];
	u16 sent = 0;
	u32 total = data_size;
	u16 curr;

	if (!src && data_size)
		return -EINVAL;
	curr = data_size >= 24 ? 24 : data_size;
	memset(chunk, 0, sizeof(chunk));
	if (data_size)
		memcpy(chunk, src, curr);
	args.keys[0] = 13;
	args.keys[1] = (u64)token | ((u64)module_id << 32) |
		       ((u64)data_size << 48) | 0x40000000000ULL;
	memcpy(&args.keys[2], chunk, 24);
	fn = READ_ONCE(notify_call);
	if (!fn)
		return -ENODEV;
	{
		int ret = fn(&args);
		if (ret)
			return ret;
		if (data_size < 25)
			return 0;
		sent = curr;
		while (sent < total) {
			u16 left = (u16)(total - sent);
			curr = left >= 24 ? 24 : left;
			memset(chunk, 0, sizeof(chunk));
			memcpy(chunk, (const u8 *)src + sent, curr);
			args.keys[0] = 13;
			args.keys[1] = (u64)token | ((u64)module_id << 32) |
				       0x30000000000ULL | ((u64)curr << 48);
			memcpy(&args.keys[2], chunk, 24);
			fn = READ_ONCE(notify_call);
			if (!fn)
				return -ENODEV;
			ret = fn(&args);
			if (ret)
				return ret;
			sent += curr;
		}
	}
	return 0;
}
EXPORT_SYMBOL_GPL(mitee_smc_notify_data);

