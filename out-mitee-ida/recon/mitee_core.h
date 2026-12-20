/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_CORE_H
#define _MITEE_CORE_H

#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include <linux/uuid.h>
#include <linux/wait.h>
#include "mitee_call.h"
#include "mitee_params.h"
#include "mitee_shm.h"
#include "mitee_tee.h"

struct platform_device;
struct mitee_tui_device;

struct mitee_session {
	struct list_head link;
	u32 id;
	u32 active;
	bool closing;
};

struct mitee_pending {
	struct list_head link;
	u32 session;
	u32 cancel_id;
};

struct mitee_context {
	struct mutex lock;
	struct list_head sessions;
	struct list_head pending;
};

struct mitee_core_msg {
	u32 cmd;
	u32 func;
	u32 session;
	u32 cancel_id;
	u32 pad;
	u32 ret;
	u32 ret_origin;
	u32 num_params;
	struct optee_msg_param params[6];
};

int mitee_tee_call(struct mitee_tee *tee, void *arg, size_t size);
void mitee_get_version(struct tee_device *dev,
		       struct tee_ioctl_version_data *version);
int mitee_open_session(struct tee_context *ctx,
		       struct tee_ioctl_open_session_arg *arg,
		       struct tee_param *params);
int mitee_close_session(struct tee_context *ctx, u32 id);
int mitee_invoke(struct tee_context *ctx, struct tee_ioctl_invoke_arg *arg,
		 struct tee_param *params);
int mitee_cancel(struct tee_context *ctx, u32 cancel_id, u32 session);
int mitee_tee_rpc(void *data, struct optee_msg_arg *arg, size_t len);
void mitee_tee_rpc_cancel(void *data);
int mitee_to_params(struct mitee_tee *tee, struct optee_msg_param *dest,
		    u32 count, const struct tee_param *src);

void mitee_tui_device_cancel(struct mitee_tui_device *device);

#endif
