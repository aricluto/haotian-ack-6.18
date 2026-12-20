// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include "mitee_supp.h"
#include "mitee_tee.h"

extern void mitee_get_version(struct tee_device *teedev,
			      struct tee_ioctl_version_data *vers);

void mitee_supp_init(struct mitee_supp *supp)
{
	mutex_init(&supp->lock);
	mutex_init(&supp->recv_lock);
	INIT_LIST_HEAD(&supp->notifier);
	idr_init(&supp->ids);
	init_waitqueue_head(&supp->wait);
	supp->sync_id = -1;
	supp->next_id = 1;
}

int mitee_supp_open(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	int ret = 0;

	mutex_lock(&tee->supp.lock);
	if (tee->supp.closed || !tee->published) {
		ret = -ESHUTDOWN;
	} else if (tee->supp.ctx) {
		ret = -EBUSY;
	} else {
		tee->supp.ctx = ctx;
		ctx->cap_memref_null = true;
	}
	mutex_unlock(&tee->supp.lock);
	return ret;
}

void mitee_supp_release(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);

	mutex_lock(&tee->supp.lock);
	if (tee->supp.ctx == ctx) {
		tee->supp.ctx = NULL;
		mitee_supp_abort_locked(&tee->supp);
	}
	mutex_unlock(&tee->supp.lock);
}

void mitee_supp_abort_locked(struct mitee_supp *supp)
{
	struct mitee_supp_request *req, *tmp;
	int id = 0;

	list_for_each_entry_safe(req, tmp, &supp->notifier, link) {
		list_del(&req->link);
		req->queued = false;
		req->ret = (u32)-65522;
		complete(&req->done);
	}
	while ((req = idr_get_next(&supp->ids, &id))) {
		idr_remove(&supp->ids, id);
		req->ret = (u32)-65522;
		req->id = 0;
		complete(&req->done);
		id++;
	}
	supp->sync_id = -1;
	supp->queued = 0;
	wake_up(&supp->wait);
}

void mitee_supp_cancel(struct mitee_supp *supp)
{
	mutex_lock(&supp->lock);
	supp->closed = true;
	mitee_supp_abort_locked(supp);
	mutex_unlock(&supp->lock);
}

u32 mitee_supp_request_inner(struct mitee_supp *supp, u32 func, u32 count,
			     struct tee_param *params,
			     struct tee_shm **allocated_shm,
			     struct tee_context *expected_ctx)
{
	struct mitee_supp_request *req;
	u32 ret;

	if (count > 6)
		return (u32)-65530;
	req = kzalloc(sizeof(*req), GFP_KERNEL);
	if (!req)
		return (u32)-65524;
	init_completion(&req->done);
	req->params = params;
	req->count = count;
	req->func = func;
	req->shm_alloc = allocated_shm != NULL;

	mutex_lock(&supp->lock);
	if (!supp->ctx || supp->closed ||
	    (expected_ctx && supp->ctx != expected_ctx)) {
		mutex_unlock(&supp->lock);
		kfree(req);
		return (u32)-65522;
	}
	req->queued = true;
	list_add_tail(&req->link, &supp->notifier);
	supp->queued++;
	wake_up(&supp->wait);
	mutex_unlock(&supp->lock);

	wait_for_completion_timeout(&req->done, 2500);

	mutex_lock(&supp->lock);
	if (req->queued) {
		list_del(&req->link);
		req->queued = false;
		supp->queued--;
		ret = (u32)-65522;
	} else {
		if (req->id) {
			mutex_unlock(&supp->lock);
			wait_for_completion(&req->done);
			mutex_lock(&supp->lock);
		}
		ret = req->ret;
	}
	mutex_unlock(&supp->lock);
	if (allocated_shm)
		*allocated_shm = req->allocated_shm;
	kfree(req);
	return ret;
}

u32 mitee_supp_request(struct mitee_supp *supp, u32 func, u32 count,
		       struct tee_param *params)
{
	return mitee_supp_request_inner(supp, func, count, params, NULL, NULL);
}

struct tee_shm *mitee_supp_shm_alloc(struct mitee_tee *tee, size_t size)
{
	struct tee_param param = {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT,
		.u.value.a = 0,
		.u.value.b = size,
		.u.value.c = 0,
	};
	struct tee_shm *shm = NULL;
	u32 ret;

	ret = mitee_supp_request_inner(&tee->supp, 6, 1, &param, &shm, NULL);
	if (ret) {
		if (ret == (u32)-65530)
			return ERR_PTR(-EINVAL);
		return ERR_PTR(-ENOMEM);
	}
	if (!shm)
		return ERR_PTR(-EINVAL);
	return shm;
}

u32 mitee_supp_shm_free(struct mitee_tee *tee, struct tee_shm *shm)
{
	struct tee_param param = {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT,
		.u.value.a = 0,
		.u.value.b = shm->id,
		.u.value.c = 0,
	};
	u32 ret;

	ret = mitee_supp_request_inner(&tee->supp, 7, 1, &param, NULL,
				       shm->ctx);
	tee_shm_put(shm);
	return ret;
}

int mitee_supp_recv(struct tee_context *ctx, u32 *func, u32 *count,
		    struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;
	struct mitee_supp_request *req;
	u32 i, meta;
	int id, ret;

	if (!supp->suspended || !*count)
		return -EINVAL;

	for (i = 0; i < *count; i++) {
		if (tee_param_is_memref(&params[i]) &&
		    params[i].u.memref.shm)
			tee_shm_put(params[i].u.memref.shm);
	}

	if (params[0].attr & ~(u64)TEE_IOCTL_PARAM_ATTR_META)
		return -EINVAL;
	for (i = 1; i < *count; i++) {
		if (params[i].attr)
			return -EINVAL;
	}
	meta = params[0].attr == TEE_IOCTL_PARAM_ATTR_META;

	for (;;) {
		mutex_lock(&supp->lock);
		if (supp->closed || supp->ctx != ctx) {
			ret = -ESHUTDOWN;
			goto unlock;
		}
		if (supp->sync_id != -1) {
			ret = -EINVAL;
			goto unlock;
		}
		if (!list_empty(&supp->notifier)) {
			req = list_first_entry(&supp->notifier,
					       struct mitee_supp_request, link);
			break;
		}
		mutex_unlock(&supp->lock);
		ret = wait_event_interruptible(supp->wait,
				supp->closed || supp->ctx != ctx ||
				supp->queued);
		if (ret)
			return ret;
	}

	if (*count - meta < req->count) {
		ret = -EINVAL;
		goto unlock;
	}
	{
		size_t need = 0;

		for (i = 0; i < req->count; i++) {
			if (tee_param_is_memref(&req->params[i]) &&
			    req->params[i].u.memref.shm)
				need++;
		}
		if (need > ARRAY_SIZE(supp->recv_shm) - supp->recv_count) {
			ret = -EOVERFLOW;
			goto unlock;
		}
	}
	if (supp->next_id >= 0x7fffffff || supp->next_id < 1)
		supp->next_id = 1;
	id = idr_alloc_cyclic(&supp->ids, req, supp->next_id, 0x7fffffff,
			      GFP_KERNEL);
	req->id = id;
	if (id < 0) {
		req->id = 0;
		ret = id;
		goto unlock;
	}
	supp->next_id = (id + 1 >= 0x7fffffff) ? 1 : id + 1;
	list_del(&req->link);
	supp->queued--;
	req->queued = false;
	if (meta) {
		params[0].attr = TEE_IOCTL_PARAM_ATTR_META |
				 TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
		params[0].u.value.a = req->id;
		params[0].u.value.b = 0;
		params[0].u.value.c = 0;
	} else {
		supp->sync_id = req->id;
	}
	memcpy(&params[meta], req->params, 32 * req->count);
	for (i = 0; i < req->count; i++) {
		struct tee_shm *shm;

		if (!tee_param_is_memref(&req->params[i]) ||
		    !req->params[i].u.memref.shm)
			continue;
		shm = req->params[i].u.memref.shm;
		refcount_inc(&shm->refcount);
		supp->recv_shm[supp->recv_count++] = shm;
	}
	ret = 0;
	*count = req->count + meta;
	*func = req->func;
unlock:
	mutex_unlock(&supp->lock);
	return ret;
}

int mitee_supp_send(struct tee_context *ctx, u32 ret, u32 count,
		    struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;
	struct mitee_supp_request *req;
	u32 i, meta;
	int id, err;

	mutex_lock(&supp->lock);
	if (supp->closed || supp->ctx != ctx) {
		err = -ESHUTDOWN;
		goto unlock;
	}
	id = supp->sync_id;
	if (id == -1) {
		u64 meta_id;

		if (!count ||
		    params[0].attr != (TEE_IOCTL_PARAM_ATTR_META |
				       TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT)) {
			err = -EINVAL;
			goto unlock;
		}
		meta_id = params[0].u.value.a;
		if (meta_id < 1 || meta_id >= 0x7fffffffULL) {
			err = -EINVAL;
			goto unlock;
		}
		id = (int)meta_id;
		meta = 1;
	} else {
		meta = 0;
	}

	req = idr_find(&supp->ids, id);
	if (!req) {
		err = -ENOENT;
		goto unlock;
	}
	if (count - meta != req->count) {
		err = -EINVAL;
		goto unlock;
	}
	for (i = meta; i < count; i++) {
		if (params[i].attr != req->params[i - meta].attr) {
			err = -EINVAL;
			goto unlock;
		}
		if ((req->params[i - meta].attr & ~1ULL) ==
		    TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT &&
		    params[i].u.memref.size > req->params[i - meta].u.memref.size) {
			err = -EINVAL;
			goto unlock;
		}
	}

	if (!ret && req->shm_alloc) {
		if (params[meta].u.value.c < 1 ||
		    params[meta].u.value.c > 0x7fffffffULL) {
			ret = (u32)-65530;
		} else {
			struct tee_shm *shm;

			shm = tee_shm_get_from_id(ctx,
						  (int)params[meta].u.value.c);
			if (!IS_ERR(shm)) {
				req->allocated_shm = shm;
			} else {
				ret = (u32)-65530;
			}
		}
	}

	for (i = 0; i < req->count; i++) {
		struct tee_param *rp = &req->params[i];
		struct tee_param *sp = &params[meta + i];

		switch (rp->attr & ~1ULL) {
		case TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT:
			rp->u.value.a = sp->u.value.a;
			rp->u.value.b = sp->u.value.b;
			rp->u.value.c = sp->u.value.c;
			break;
		case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT:
			rp->u.memref.size = sp->u.memref.size;
			break;
		default:
			break;
		}
	}

	idr_remove(&supp->ids, id);
	req->id = 0;
	supp->sync_id = -1;
	req->ret = ret;
	complete(&req->done);
	err = 0;

unlock:
	mutex_unlock(&supp->lock);
	return err;
}

static long mitee_supp_ioctl(struct file *file, unsigned int cmd,
			     unsigned long arg)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	const struct file_operations *core_fops = tee->supp.core_fops;
	u32 i, count;
	long ret;

	if (cmd != TEE_IOC_SUPPL_RECV)
		return core_fops->unlocked_ioctl(file, cmd, arg);
	if (mutex_lock_interruptible(&tee->supp.recv_lock))
		return -ERESTARTSYS;
	tee->supp.suspended = true;
	ret = core_fops->unlocked_ioctl(file, cmd, arg);
	count = tee->supp.recv_count;
	tee->supp.suspended = false;
	for (i = 0; i < count; i++) {
		tee_shm_put(tee->supp.recv_shm[i]);
		tee->supp.recv_shm[i] = NULL;
	}
	tee->supp.recv_count = 0;
	mutex_unlock(&tee->supp.recv_lock);
	return ret;
}

static int mitee_supp_file_open(struct inode *inode, struct file *file)
{
	struct tee_device *teedev = container_of(inode->i_cdev,
						 struct tee_device, cdev);
	struct mitee_tee *tee = tee_get_drvdata(teedev);
	const struct file_operations *core_fops = tee->supp.core_fops;

	return core_fops->open(inode, file);
}

static int mitee_supp_file_release(struct inode *inode, struct file *file)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	const struct file_operations *core_fops = tee->supp.core_fops;

	mutex_lock(&tee->supp.lock);
	if (tee->supp.ctx == ctx) {
		tee->supp.ctx = NULL;
		mitee_supp_abort_locked(&tee->supp);
	}
	mutex_unlock(&tee->supp.lock);
	return core_fops->release(inode, file);
}

static const struct file_operations mitee_supp_fops = {
	.owner = THIS_MODULE,
	.open = mitee_supp_file_open,
	.release = mitee_supp_file_release,
	.unlocked_ioctl = mitee_supp_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

int mitee_supp_device_init(struct mitee_tee *tee)
{
	struct tee_device *teedev = tee->supplicant;
	const struct file_operations *fops = teedev->cdev.ops;

	if (!fops || !fops->open || !fops->release || !fops->unlocked_ioctl)
		return -EINVAL;
	tee->supp.core_fops = (void *)fops;
	teedev->cdev.ops = &mitee_supp_fops;
	return 0;
}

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

