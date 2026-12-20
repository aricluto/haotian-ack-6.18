// SPDX-License-Identifier: GPL-2.0-only
/* Notification packing recovered from haotian mitee_dlkm. */
#include <linux/compiler.h>
#include <linux/export.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include "mitee_recovered.h"

#define MITEE_NOTIFY_CONNECT 1U
#define MITEE_NOTIFY_SIGNAL 2U
#define MITEE_NOTIFY_FRAGMENT 3U
#define MITEE_NOTIFY_DATA 4U
#define MITEE_NOTIFY_DATA_SIZE 24U

static mitee_call_fn notify_call;

/* The eventual transport must drain users before clearing this callback. */
void mitee_smc_notify_init(mitee_call_fn call)
{
	WRITE_ONCE(notify_call, call);
}

static int mitee_smc_notify_send(u8 module_id, u8 type, u32 token,
				 u16 size, const u64 payload[3])
{
	mitee_call_fn call = READ_ONCE(notify_call);
	union mitee_call_args args = { .words = {
		MITEE_CMD_NOTIFY,
		(u64)token | ((u64)module_id << 32) | ((u64)type << 40) |
		((u64)size << 48), payload[0], payload[1], payload[2],
	} };
	int ret;

	if (!call)
		return -ENODEV;
	ret = call(&args);
	if (type == MITEE_NOTIFY_CONNECT && !ret)
		return (int)args.words[0];
	return ret;
}

u32 mitee_smc_notify_connect(u8 module_id, u32 magic)
{
	const u64 payload[3] = { 0 };

	return (u32)mitee_smc_notify_send(module_id, MITEE_NOTIFY_CONNECT,
					  magic, 0, payload);
}
EXPORT_SYMBOL(mitee_smc_notify_connect);

int mitee_smc_notify_signal(u8 module_id, u32 token, u8 challenge)
{
	const u64 payload[3] = { challenge, 0, 0 };

	return mitee_smc_notify_send(module_id, MITEE_NOTIFY_SIGNAL,
				   token, 1, payload);
}
EXPORT_SYMBOL(mitee_smc_notify_signal);

int mitee_smc_notify_data(u8 module_id, u32 token, const void *data, u16 size)
{
	const u8 *bytes = data;
	u64 payload[3] = { 0 };
	u16 sent = 0, count = min_t(u16, size, MITEE_NOTIFY_DATA_SIZE);
	int ret;

	if (!data && size)
		return -EINVAL;
	if (count)
		memcpy(payload, bytes, count);
	ret = mitee_smc_notify_send(module_id, MITEE_NOTIFY_DATA, token,
				    size, payload);
	if (ret)
		return ret;
	sent = count;
	while (sent < size) {
		count = min_t(u16, size - sent, MITEE_NOTIFY_DATA_SIZE);
		/* Stock keeps previous tail bytes; payload length excludes them. */
		memcpy(payload, bytes + sent, count);
		ret = mitee_smc_notify_send(module_id, MITEE_NOTIFY_FRAGMENT,
					    token, count, payload);
		if (ret)
			return ret;
		sent += count;
	}
	return 0;
}
EXPORT_SYMBOL(mitee_smc_notify_data);
