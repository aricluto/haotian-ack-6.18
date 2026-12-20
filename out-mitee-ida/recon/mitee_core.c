// SPDX-License-Identifier: GPL-2.0-only
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/jiffies.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/rcupdate.h>
#include <linux/rwsem.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include <linux/uuid.h>
#include <linux/wait.h>
#include "mitee_core.h"
#include "mitee_memory.h"
#include "mitee_params.h"
#include "mitee_rpc.h"
#include "mitee_smc_notify.h"
#include "mitee_supp.h"
#include "mitee_tasks.h"
#include "mitee_tee.h"

#define MITEE_PARAM_NONE		0
#define MITEE_PARAM_VALUE_MAX		3
#define MITEE_PARAM_MEMREF_MIN		5
#define MITEE_PARAM_MEMREF_MAX		7
#define MITEE_PARAM_SHM_MIN		9
#define MITEE_PARAM_SHM_MAX		11
#define MITEE_OPEN_SESSION_META_ATTR	0x101
#define MITEE_MSG_OPEN_SESSION		0
#define MITEE_MSG_INVOKE		1
#define MITEE_MSG_CLOSE_SESSION		2
#define MITEE_MSG_CANCEL		3
#define MITEE_RPC_CMD_CALL		3
#define MITEE_RPC_CMD_RETURN		4
#define MITEE_RPC_CMD_GET_TIME		5
#define MITEE_RPC_CMD_SHM_ALLOC		6
#define MITEE_RPC_CMD_SHM_FREE		7
#define MITEE_RPC_CMD_UNSUPPORTED	20
#define MITEE_RPC_CMD_I2C		21
#define MITEE_RPC_CMD_CALLBACK		90
#define MITEE_RET_BAD_PARAM		((u32)-65530)
#define MITEE_RET_OP_NOT_SUPPORTED	((u32)-65526)
#define MITEE_RET_OUT_OF_MEMORY		((u32)-65524)
#define MITEE_RET_COMMUNICATION		((u32)-65522)
#define MITEE_RET_NOT_FOUND		((u32)-65520)

static bool mitee_path_allowed(const char *path)
{
	if (!strncmp(path, "/vendor/bin", 11) &&
	    (path[11] == '\0' || path[11] == '/'))
		return true;
	if (!strncmp(path, "/odm/bin", 8) &&
	    (path[8] == '\0' || path[8] == '/'))
		return true;
	if (!strncmp(path, "/apex/com.google.android.widevine/bin/hw", 40) &&
	    (path[40] == '\0' || path[40] == '/'))
		return true;
	return false;
}

static int mitee_check_exec_path(void)
{
	struct mm_struct *mm = current->mm;
	struct file *file;
	char *buf;
	char *path;
	int ret = 0;

	if (!mm)
		return 0;
	rcu_read_lock();
	file = get_file_rcu(&mm->exe_file);
	rcu_read_unlock();
	if (!file)
		return -EACCES;
	buf = kmalloc(512, GFP_KERNEL);
	if (!buf) {
		fput(file);
		return -ENOMEM;
	}
	path = d_path(&file->f_path, buf, 512);
	if (IS_ERR(path))
		ret = (int)PTR_ERR(path);
	else if (!mitee_path_allowed(path))
		ret = -EACCES;
	kfree(buf);
	fput(file);
	return ret;
}

int mitee_to_params(struct mitee_tee *tee, struct optee_msg_param *dest,
		    u32 count, const struct tee_param *src)
{
	u32 i;

	(void)tee;
	for (i = 0; i < count; i++) {
		u64 attr = src[i].attr;

		memset(&dest[i], 0, sizeof(dest[i]));
		if (!attr)
			continue;
		if (attr <= MITEE_PARAM_VALUE_MAX) {
			dest[i].attr = attr;
			dest[i].u.value.a = src[i].u.value.a;
			dest[i].u.value.b = src[i].u.value.b;
			dest[i].u.value.c = src[i].u.value.c;
			continue;
		}
		if (attr == 4 || attr > MITEE_PARAM_MEMREF_MAX)
			return -EINVAL;
		{
			size_t off = src[i].u.memref.shm_offs;
			size_t size = src[i].u.memref.size;
			struct tee_shm *shm = src[i].u.memref.shm;

			if (!shm) {
				dest[i].attr = attr + 4;
				dest[i].u.value.b = size;
				continue;
			}
			if (off > shm->size || size > shm->size - off)
				return -EINVAL;
			if (shm->flags & TEE_SHM_DYNAMIC) {
				if (off >> 48)
					return -EINVAL;
				dest[i].attr = attr;
				dest[i].u.fmem.offs_low = (u32)off;
				dest[i].u.fmem.offs_high = (u16)(off >> 32);
				dest[i].u.fmem.internal_offs =
					(u16)shm->offset;
				dest[i].u.fmem.size = size;
				dest[i].u.fmem.global_id = shm->sec_world_id;
			} else {
				phys_addr_t pa;
				int ret = tee_shm_get_pa(shm, 0, &pa);

				if (ret)
					return ret;
				dest[i].attr = attr + 4;
				dest[i].u.value.a = pa + off;
				dest[i].u.value.b = size;
				dest[i].u.value.c = (u64)(unsigned long)shm;
			}
		}
	}
	return 0;
}

int mitee_tee_call(struct mitee_tee *tee, void *arg, size_t size)
{
	if (tee->published != true)
		return -ESHUTDOWN;
	return mitee_tasks_call(&tee->tasks, arg, size);
}

void mitee_get_version(struct tee_device *dev,
		       struct tee_ioctl_version_data *version)
{
	struct mitee_tee *tee = tee_get_drvdata(dev);

	version->impl_id = 1;
	version->impl_caps = 1;
	version->gen_caps = (dev == tee->supplicant) ? 1 : 5;
}

int mitee_open_session(struct tee_context *ctx,
		       struct tee_ioctl_open_session_arg *arg,
		       struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *cdata = ctx->data;
	struct mitee_core_msg msg = {};
	struct mitee_pending pending = {};
	struct mitee_session *sess;
	struct mitee_session *iter;
	uuid_t client_uuid = {};
	u32 count = arg->num_params;
	int ret;

	if (count > 4)
		return -EINVAL;
	ret = mitee_check_exec_path();
	if (ret)
		return ret;
	ret = tee_session_calc_client_uuid(&client_uuid, arg->clnt_login,
					   arg->clnt_uuid);
	if (ret)
		return ret;
	sess = kzalloc(sizeof(*sess), GFP_KERNEL);
	if (!sess)
		return -ENOMEM;

	msg.cmd = MITEE_MSG_OPEN_SESSION;
	msg.session = 0;
	msg.cancel_id = arg->cancel_id;
	msg.num_params = count + 2;
	msg.params[0].attr = MITEE_OPEN_SESSION_META_ATTR;
	memcpy(msg.params[0].u.octets, arg->uuid, TEE_IOCTL_UUID_LEN);
	msg.params[1].attr = MITEE_OPEN_SESSION_META_ATTR;
	memcpy(msg.params[1].u.octets, client_uuid.b, TEE_IOCTL_UUID_LEN);
	msg.params[1].u.value.c = arg->clnt_login;
	ret = mitee_to_params(tee, &msg.params[2], count, params);
	if (ret) {
		kfree(sess);
		return ret;
	}

	pending.session = 0;
	pending.cancel_id = arg->cancel_id;
	INIT_LIST_HEAD(&pending.link);
	mutex_lock(&cdata->lock);
	list_add_tail(&pending.link, &cdata->pending);
	mutex_unlock(&cdata->lock);

	if (tee->published != true) {
		mutex_lock(&cdata->lock);
		list_del(&pending.link); INIT_LIST_HEAD(&pending.link);
		mutex_unlock(&cdata->lock);
		goto soft_fail_free;
	}
	ret = mitee_tasks_call(&tee->tasks, &msg, sizeof(msg));
	mutex_lock(&cdata->lock);
	list_del(&pending.link); INIT_LIST_HEAD(&pending.link);
	mutex_unlock(&cdata->lock);
	if (ret)
		goto soft_fail_free;

	if (msg.ret) {
		ret = mitee_from_params(tee, params, count, &msg.params[2],
					false);
		if (ret)
			goto soft_fail_free;
		arg->session = msg.session;
		arg->ret = msg.ret;
		arg->ret_origin = msg.ret_origin;
		kfree(sess);
		return 0;
	}

	mutex_lock(&cdata->lock);
	list_for_each_entry(iter, &cdata->sessions, link) {
		if (iter->id == msg.session) {
			mutex_unlock(&cdata->lock);
			goto soft_fail_free;
		}
	}
	sess->id = msg.session;
	sess->closing = true;
	list_add_tail(&sess->link, &cdata->sessions);
	mutex_unlock(&cdata->lock);

	ret = mitee_from_params(tee, params, count, &msg.params[2], false);
	if (!ret) {
		arg->session = msg.session;
		arg->ret = msg.ret;
		arg->ret_origin = msg.ret_origin;
		mutex_lock(&cdata->lock);
		sess->closing = false;
		mutex_unlock(&cdata->lock);
		return 0;
	}
	{
		struct mitee_core_msg close_msg = {};

		close_msg.cmd = MITEE_MSG_CLOSE_SESSION;
		close_msg.session = msg.session;
		if (tee->published == true &&
		    mitee_tasks_call(&tee->tasks, &close_msg, 0x20) == 0) {
			mutex_lock(&cdata->lock);
			list_del(&sess->link); INIT_LIST_HEAD(&sess->link);
			mutex_unlock(&cdata->lock);
			kfree(sess);
		}
	}
	goto soft_fail;

soft_fail_free:
	kfree(sess);
soft_fail:
	arg->session = 0;
	arg->ret = MITEE_RET_COMMUNICATION;
	arg->ret_origin = 2;
	return 0;
}

int mitee_close_session(struct tee_context *ctx, u32 id)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *cdata = ctx->data;
	struct mitee_core_msg msg = {};
	struct mitee_session *sess = NULL;
	struct mitee_session *iter;
	int ret;

	mutex_lock(&cdata->lock);
	list_for_each_entry(iter, &cdata->sessions, link) {
		if (iter->id == id) {
			sess = iter;
			break;
		}
	}
	if (!sess || sess->closing) {
		ret = -EINVAL;
		goto out_unlock;
	}
	if (sess->active) {
		ret = -EBUSY;
		goto out_unlock;
	}
	sess->closing = true;
	mutex_unlock(&cdata->lock);

	msg.cmd = MITEE_MSG_CLOSE_SESSION;
	msg.session = id;
	if (tee->published != true) {
		mutex_lock(&cdata->lock);
		ret = -ESHUTDOWN;
		sess->closing = false;
		mutex_unlock(&cdata->lock);
		return ret;
	}
	ret = mitee_tasks_call(&tee->tasks, &msg, 0x20);
	mutex_lock(&cdata->lock);
	if (ret) {
		sess->closing = false;
		mutex_unlock(&cdata->lock);
		return ret;
	}
	list_del(&sess->link); INIT_LIST_HEAD(&sess->link);
	kfree(sess);
	mutex_unlock(&cdata->lock);
	return 0;

out_unlock:
	mutex_unlock(&cdata->lock);
	return ret;
}

int mitee_invoke(struct tee_context *ctx, struct tee_ioctl_invoke_arg *arg,
		 struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *cdata = ctx->data;
	struct mitee_core_msg msg = {};
	struct mitee_pending pending = {};
	struct mitee_session *sess = NULL;
	struct mitee_session *iter;
	u32 count = arg->num_params;
	int ret;

	if (count > 6)
		return -EINVAL;
	msg.cmd = MITEE_MSG_INVOKE;
	msg.func = arg->func;
	msg.session = arg->session;
	msg.cancel_id = arg->cancel_id;
	msg.num_params = count;
	pending.session = arg->session;
	pending.cancel_id = arg->cancel_id;
	INIT_LIST_HEAD(&pending.link);

	mutex_lock(&cdata->lock);
	list_for_each_entry(iter, &cdata->sessions, link) {
		if (iter->id == arg->session) {
			sess = iter;
			break;
		}
	}
	if (!sess || sess->closing) {
		ret = -EINVAL;
		goto out_unlock;
	}
	sess->active++;
	list_add_tail(&pending.link, &cdata->pending);
	mutex_unlock(&cdata->lock);

	ret = mitee_to_params(tee, msg.params, count, params);
	if (!ret) {
		if (tee->published != true ||
		    mitee_tasks_call(&tee->tasks, &msg, sizeof(msg)) != 0 ||
		    mitee_from_params(tee, params, count, msg.params, false) != 0) {
			arg->ret = MITEE_RET_COMMUNICATION;
			arg->ret_origin = 2;
		} else {
			arg->ret = msg.ret;
			arg->ret_origin = msg.ret_origin;
		}
	}
	mutex_lock(&cdata->lock);
	list_del(&pending.link); INIT_LIST_HEAD(&pending.link);
	sess->active--;
	mutex_unlock(&cdata->lock);
	return ret;

out_unlock:
	mutex_unlock(&cdata->lock);
	return ret;
}

int mitee_cancel(struct tee_context *ctx, u32 cancel_id, u32 session)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *cdata = ctx->data;
	struct mitee_core_msg msg = {};
	struct mitee_pending *pending;
	bool found = false;

	mutex_lock(&cdata->lock);
	list_for_each_entry(pending, &cdata->pending, link) {
		if (pending->session == session &&
		    pending->cancel_id == cancel_id) {
			found = true;
			break;
		}
	}
	mutex_unlock(&cdata->lock);
	if (!found)
		return -EINVAL;

	msg.cmd = MITEE_MSG_CANCEL;
	msg.session = session;
	msg.cancel_id = cancel_id;
	if (tee->published != true)
		return -ESHUTDOWN;
	return mitee_tasks_call(&tee->tasks, &msg, 0x20);
}

void mitee_tee_rpc_cancel(void *data)
{
	struct mitee_tee *tee = data;
	tee->rpc_cancelled = true;
	wake_up_all(&tee->rpc_wait);
	mitee_supp_cancel(&tee->supp);
	if (tee->tui)
		mitee_tui_device_cancel((struct mitee_tui_device *)tee->tui);
	mitee_rpc_dispatch_cancel(&tee->rpc);
}

static __always_inline int mitee_rpc_get_time(struct mitee_tee *tee, struct optee_msg_arg *arg,
			      u32 count, struct optee_msg_param *in)
{
	u32 ms;
	unsigned long timeout;

	if (count != 1 || in[0].attr != 1 ||
	    (in[0].u.value.a >> 32) != 0)
		return -1;
	ms = (u32)in[0].u.value.a;
	timeout = msecs_to_jiffies(ms);
	if (tee->rpc_cancelled && timeout == 0)
		timeout = 1;
	if (tee->rpc_cancelled)
		goto out;
	if (timeout == 0)
		goto out;
	{
		long remaining = msecs_to_jiffies((u32)in[0].u.value.a);
		struct wait_queue_entry wait;
		long wait_ret;

		init_wait_entry(&wait, 0);
		wait_ret = prepare_to_wait_event(&tee->rpc_wait, &wait,
						 TASK_INTERRUPTIBLE);
		if (tee->rpc_cancelled && remaining == 0)
			remaining = 1;
		if (tee->rpc_cancelled || remaining == 0) {
			finish_wait(&tee->rpc_wait, &wait);
			timeout = remaining;
		} else {
			while (wait_ret == 0) {
				remaining = schedule_timeout(remaining);
				wait_ret = prepare_to_wait_event(&tee->rpc_wait,
								 &wait,
								 TASK_INTERRUPTIBLE);
				if (tee->rpc_cancelled && remaining == 0)
					remaining = 1;
				if (!tee->rpc_cancelled && remaining != 0)
					continue;
				break;
			}
			finish_wait(&tee->rpc_wait, &wait);
			timeout = remaining;
			if (wait_ret && remaining != 0)
				timeout = 1;
		}
	}
out:
	if (timeout == 0) {
		if (tee->rpc_cancelled)
			arg->ret = MITEE_RET_COMMUNICATION;
		else
			arg->ret = 0;
	} else {
		arg->ret = MITEE_RET_COMMUNICATION;
	}
	return 0;
}

int mitee_tee_rpc(void *data, struct optee_msg_arg *arg, size_t len)
{
	struct mitee_tee *tee = data;
	struct optee_msg_param *in;
	u32 count;
	int ret;
	u32 cmd;

	if (!arg || len < 0x20)
		return -EINVAL;
	count = arg->num_params;
	if (count > 6 || len < 32 * (size_t)count + 32)
		return -EINVAL;
	arg->ret_origin = 2;
	if (tee->rpc_cancelled) {
		arg->ret = MITEE_RET_COMMUNICATION;
		return 0;
	}
	in = (struct optee_msg_param *)(void *)arg->params;
	cmd = arg->cmd;
	if (cmd == MITEE_RPC_CMD_CALL || cmd == MITEE_RPC_CMD_RETURN ||
	    cmd == MITEE_RPC_CMD_CALLBACK) {
		ret = mitee_rpc_dispatch_call(&tee->rpc, arg, len);
		if (ret)
			return ret;
		return 0;
	}
	if (cmd == MITEE_RPC_CMD_SHM_ALLOC) {
		arg->ret = mitee_rpc_shm_alloc(tee, arg);
		return 0;
	}
	if (cmd == MITEE_RPC_CMD_SHM_FREE) {
		arg->ret = mitee_rpc_shm_free(tee, arg);
		return 0;
	}
	if (cmd == MITEE_RPC_CMD_UNSUPPORTED) {
		arg->ret = MITEE_RET_OP_NOT_SUPPORTED;
		return 0;
	}
	if (cmd == MITEE_RPC_CMD_I2C) {
		arg->ret = mitee_rpc_i2c(tee, arg);
		return 0;
	}
	if (cmd == MITEE_RPC_CMD_GET_TIME) {
		if (mitee_rpc_get_time(tee, arg, count, in) < 0)
			arg->ret = MITEE_RET_BAD_PARAM;
		return 0;
	}
	{
		struct tee_param params[6] = {};
		u32 i;

		if (mitee_from_params(tee, params, count, in, true) != 0) {
			arg->ret = MITEE_RET_BAD_PARAM;
			return 0;
		}
		arg->ret = mitee_supp_request(&tee->supp, cmd, count, params);
		for (i = 0; i < count; i++) {
			u64 attr = params[i].attr;

			if ((attr & ~1ULL) == 2) {
				in[i].u.value.a = params[i].u.value.a;
				in[i].u.value.b = params[i].u.value.b;
				in[i].u.value.c = params[i].u.value.c;
			} else if ((attr & ~1ULL) == 6) {
				in[i].u.fmem.size = params[i].u.memref.size;
			}
		}
		mitee_params_put(params, count);
	}
	return 0;
}

