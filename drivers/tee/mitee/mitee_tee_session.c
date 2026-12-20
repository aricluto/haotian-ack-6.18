// SPDX-License-Identifier: GPL-2.0-only
/* Haotian session ABI 0x0450..0x0c00, version/open 0x1f04/0x0d5c. */
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/file.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include "mitee_tee.h"

struct mitee_session {
	struct list_head link;
	u32 id;
	u32 active;
	bool closing;
};

struct mitee_context {
	struct mutex lock; /* Session membership; never held across a yielding call. */
	struct list_head sessions;
	struct list_head pending;
};

struct mitee_pending {
	struct list_head link;
	u32 session;
	u32 cancel_id;
};

int mitee_tee_call(struct mitee_tee *tee, struct optee_msg_arg *arg, size_t capacity)
{
	if (!READ_ONCE(tee->ready))
		return -ESHUTDOWN;
	return mitee_tasks_call(&tee->tasks, arg, capacity);
}

static void mitee_get_version(struct tee_device *dev, struct tee_ioctl_version_data *version)
{
	struct mitee_tee *tee = tee_get_drvdata(dev);

	memset(version, 0, sizeof(*version));
	version->impl_id = TEE_IMPL_ID_OPTEE;
	version->impl_caps = TEE_OPTEE_CAP_TZ;
	version->gen_caps = TEE_GEN_CAP_GP;
	if (dev != tee->supplicant)
		version->gen_caps |= TEE_GEN_CAP_REG_MEM;
}

static int mitee_client_open(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data;

	if (!READ_ONCE(tee->ready))
		return -ESHUTDOWN;
	data = kzalloc(sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	mutex_init(&data->lock);
	INIT_LIST_HEAD(&data->sessions);
	INIT_LIST_HEAD(&data->pending);
	ctx->data = data;
	ctx->cap_memref_null = true;
	return 0;
}

static struct mitee_session *mitee_find_session(struct mitee_context *data, u32 id)
{
	struct mitee_session *session;

	list_for_each_entry(session, &data->sessions, link)
		if (session->id == id)
			return session;
	return NULL;
}

static int mitee_close_id(struct mitee_tee *tee, u32 session)
{
	struct optee_msg_arg arg = { .cmd = OPTEE_MSG_CMD_CLOSE_SESSION, .session = session };

	return mitee_tee_call(tee, &arg, sizeof(arg));
}

static void mitee_client_release(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data = ctx->data;
	struct mitee_session *session, *next;

	if (!data)
		return;
	list_for_each_entry_safe(session, next, &data->sessions, link) {
		mitee_close_id(tee, session->id);
		list_del(&session->link);
		kfree(session);
	}
	kfree(data);
	ctx->data = NULL;
}

static bool mitee_ca_prefix(const char *path, const char *prefix)
{
	size_t size = strlen(prefix);

	return !strncmp(path, prefix, size) && (!path[size] || path[size] == '/');
}

static int mitee_ca_allowed(void)
{
	struct file *exe;
	char *buffer, *path;
	int ret = 0;

	if (!current->mm)
		return 0;
	/* current->mm is stable during this ioctl; exe_file may change under RCU.
	 * get_task_exe_file() is not exported to modules on this 6.6 base.
	 */
	rcu_read_lock();
	exe = get_file_rcu(&current->mm->exe_file);
	rcu_read_unlock();
	if (!exe)
		return -EACCES;
	buffer = kmalloc(512, GFP_KERNEL);
	if (!buffer) {
		fput(exe);
		return -ENOMEM;
	}
	path = d_path(&exe->f_path, buffer, 512);
	if (IS_ERR(path))
		ret = PTR_ERR(path);
	else if (!mitee_ca_prefix(path, "/vendor/bin") && !mitee_ca_prefix(path, "/odm/bin") &&
		 !mitee_ca_prefix(path, "/apex/com.google.android.widevine/bin/hw"))
		ret = -EACCES;
	kfree(buffer);
	fput(exe);
	return ret;
}

static int mitee_open_session(struct tee_context *ctx, struct tee_ioctl_open_session_arg *user,
			      struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data = ctx->data;
	union mitee_shm_arg storage = {};
	struct optee_msg_arg *arg = (void *)storage.bytes;
	struct mitee_session *session;
	struct mitee_pending pending = { .cancel_id = user->cancel_id };
	uuid_t client;
	bool opened;
	int ret;

	if (user->num_params > MITEE_SHM_MAX_PARAMS - 2)
		return -EINVAL;
	ret = mitee_ca_allowed();
	if (ret)
		return ret;
	ret = tee_session_calc_client_uuid(&client, user->clnt_login, user->clnt_uuid);
	if (ret)
		return ret;
	session = kzalloc(sizeof(*session), GFP_KERNEL);
	if (!session)
		return -ENOMEM;
	arg->cmd = OPTEE_MSG_CMD_OPEN_SESSION;
	arg->cancel_id = user->cancel_id;
	arg->num_params = user->num_params + 2;
	arg->params[0].attr = OPTEE_MSG_ATTR_TYPE_VALUE_INPUT | OPTEE_MSG_ATTR_META;
	memcpy(&arg->params[0].u.value, user->uuid, sizeof(user->uuid));
	arg->params[1].attr = OPTEE_MSG_ATTR_TYPE_VALUE_INPUT | OPTEE_MSG_ATTR_META;
	memcpy(&arg->params[1].u.value, &client, sizeof(client));
	arg->params[1].u.value.c = user->clnt_login;
	ret = mitee_to_params(tee, arg->params + 2, user->num_params, params);
	if (ret)
		goto free;
	mutex_lock(&data->lock);
	list_add_tail(&pending.link, &data->pending);
	mutex_unlock(&data->lock);
	ret = mitee_tee_call(tee, arg, sizeof(storage));
	mutex_lock(&data->lock);
	list_del(&pending.link);
	mutex_unlock(&data->lock);
	if (ret) {
		user->ret = MITEE_COMMUNICATION;
		user->ret_origin = MITEE_ORIGIN_COMMS;
		user->session = 0;
		ret = 0;
		goto free;
	}
	opened = !arg->ret;
	if (opened) {
		mutex_lock(&data->lock);
		if (mitee_find_session(data, arg->session)) {
			/* A malformed duplicate reply must not close an existing session. */
			mutex_unlock(&data->lock);
			user->ret = MITEE_COMMUNICATION;
			user->ret_origin = MITEE_ORIGIN_COMMS;
			user->session = 0;
			goto free;
		}
		session->id = arg->session;
		session->closing = true;
		list_add_tail(&session->link, &data->sessions);
		mutex_unlock(&data->lock);
	}
	ret = mitee_from_params(tee, params, user->num_params, arg->params + 2, false);
	if (ret) {
		if (opened) {
			if (mitee_close_id(tee, arg->session)) {
				/* Keep the unexposed ID blocked until release can close it. */
				session = NULL;
			} else {
				mutex_lock(&data->lock);
				list_del(&session->link);
				mutex_unlock(&data->lock);
			}
		}
		user->ret = MITEE_COMMUNICATION;
		user->ret_origin = MITEE_ORIGIN_COMMS;
		user->session = 0;
		ret = 0;
		goto free;
	}
	user->session = arg->session;
	user->ret = arg->ret;
	user->ret_origin = arg->ret_origin;
	if (opened) {
		mutex_lock(&data->lock);
		session->closing = false;
		mutex_unlock(&data->lock);
		session = NULL;
	}
free:
	kfree(session);
	return ret;
}

static int mitee_close_session(struct tee_context *ctx, u32 id)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data = ctx->data;
	struct mitee_session *session;
	int ret = -EINVAL;

	mutex_lock(&data->lock);
	session = mitee_find_session(data, id);
	if (!session || session->closing) {
		mutex_unlock(&data->lock);
		return -EINVAL;
	}
	if (session->active) {
		mutex_unlock(&data->lock);
		return -EBUSY;
	}
	session->closing = true;
	mutex_unlock(&data->lock);
	ret = mitee_close_id(tee, id);
	mutex_lock(&data->lock);
	if (!ret) {
		list_del(&session->link);
		kfree(session);
	} else {
		session->closing = false;
	}
	mutex_unlock(&data->lock);
	return ret;
}

static int mitee_invoke(struct tee_context *ctx, struct tee_ioctl_invoke_arg *user,
			struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data = ctx->data;
	union mitee_shm_arg storage = {};
	struct optee_msg_arg *arg = (void *)storage.bytes;
	struct mitee_session *session;
	struct mitee_pending pending = {
		.session = user->session, .cancel_id = user->cancel_id,
	};
	int ret;

	if (user->num_params > MITEE_SHM_MAX_PARAMS)
		return -EINVAL;
	mutex_lock(&data->lock);
	session = mitee_find_session(data, user->session);
	if (!session || session->closing) {
		mutex_unlock(&data->lock);
		return -EINVAL;
	}
	session->active++;
	list_add_tail(&pending.link, &data->pending);
	mutex_unlock(&data->lock);
	arg->cmd = OPTEE_MSG_CMD_INVOKE_COMMAND;
	arg->func = user->func;
	arg->session = user->session;
	arg->cancel_id = user->cancel_id;
	arg->num_params = user->num_params;
	ret = mitee_to_params(tee, arg->params, user->num_params, params);
	if (!ret) {
		ret = mitee_tee_call(tee, arg, sizeof(storage));
		if (!ret)
			ret = mitee_from_params(tee, params, user->num_params, arg->params, false);
		user->ret = ret ? MITEE_COMMUNICATION : arg->ret;
		user->ret_origin = ret ? MITEE_ORIGIN_COMMS : arg->ret_origin;
		ret = 0;
	}
	mutex_lock(&data->lock);
	list_del(&pending.link);
	session->active--;
	mutex_unlock(&data->lock);
	return ret;
}

static int mitee_cancel(struct tee_context *ctx, u32 cancel_id, u32 session)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data = ctx->data;
	struct mitee_pending *pending;
	struct optee_msg_arg arg = {
		.cmd = OPTEE_MSG_CMD_CANCEL,
		.session = session,
		.cancel_id = cancel_id,
	};
	bool allowed = false;

	/* Include pending opens (session zero), without permitting foreign clients. */
	mutex_lock(&data->lock);
	list_for_each_entry(pending, &data->pending, link) {
		if (pending->session == session && pending->cancel_id == cancel_id) {
			allowed = true;
			break;
		}
	}
	mutex_unlock(&data->lock);
	return allowed ? mitee_tee_call(tee, &arg, sizeof(arg)) : -EINVAL;
}

static const struct tee_driver_ops mitee_client_ops = {
	.get_version = mitee_get_version,
	.open = mitee_client_open,
	.release = mitee_client_release,
	.open_session = mitee_open_session,
	.close_session = mitee_close_session,
	.invoke_func = mitee_invoke,
	.cancel_req = mitee_cancel,
	.shm_register = mitee_memory_register,
	.shm_unregister = mitee_memory_unregister,
};

const struct tee_desc mitee_client_desc = {
	.name = "mitee-clnt",
	.ops = &mitee_client_ops,
	.owner = THIS_MODULE,
};

static const struct tee_driver_ops mitee_supp_ops = {
	.get_version = mitee_get_version,
	.open = mitee_supp_open,
	.release = mitee_supp_release,
	.supp_recv = mitee_supp_recv,
	.supp_send = mitee_supp_send,
	.shm_register = mitee_memory_register,
	.shm_unregister = mitee_memory_unregister,
};

const struct tee_desc mitee_supp_desc = {
	.name = "mitee-supp",
	.ops = &mitee_supp_ops,
	.owner = THIS_MODULE,
	.flags = TEE_DESC_PRIVILEGED,
};
