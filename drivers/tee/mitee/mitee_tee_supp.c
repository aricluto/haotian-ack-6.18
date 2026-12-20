// SPDX-License-Identifier: GPL-2.0-only
/* Stock 0x78c8..0x8068; request IDs own no pointers into expired workers. */
#include <linux/completion.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/slab.h>
#include "mitee_tee.h"
#include "../tee_private.h"

struct mitee_supp_request {
	struct list_head link;
	struct completion done;
	struct tee_param *params;
	u32 count;
	u32 func;
	u32 result;
	int id;
	bool queued;
	bool shm_alloc;
	struct tee_shm *allocated_shm;
};

void mitee_supp_init(struct mitee_supp *supp)
{
	mutex_init(&supp->lock);
	mutex_init(&supp->recv_lock);
	INIT_LIST_HEAD(&supp->requests);
	idr_init(&supp->ids);
	init_waitqueue_head(&supp->wait);
	supp->sync_id = -1;
	supp->next_id = 1;
}

static long mitee_supp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;
	long ret;
	u32 n;

	if (cmd != TEE_IOC_SUPPL_RECV)
		return supp->core_fops->unlocked_ioctl(file, cmd, arg);
	if (mutex_lock_interruptible(&supp->recv_lock))
		return -ERESTARTSYS;
	supp->receiving = true;
	ret = supp->core_fops->unlocked_ioctl(file, cmd, arg);
	supp->receiving = false;
	/* The core dereferences shm->id after ->supp_recv() has returned. */
	for (n = 0; n < supp->recv_count; n++) {
		tee_shm_put(supp->recv_shm[n]);
		supp->recv_shm[n] = NULL;
	}
	supp->recv_count = 0;
	mutex_unlock(&supp->recv_lock);
	return ret;
}

static int mitee_supp_file_open(struct inode *inode, struct file *file)
{
	struct tee_device *dev = container_of(inode->i_cdev, struct tee_device, cdev);
	struct mitee_tee *tee = tee_get_drvdata(dev);

	return tee->supp.core_fops->open(inode, file);
}

static int mitee_supp_file_release(struct inode *inode, struct file *file)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);

	/* SHM may pin ctx after the last userspace file closes. Abort requests
	 * now, rather than waiting for the core's final context release callback.
	 * The later callback is harmless when this connection is already gone.
	 */
	mitee_supp_release(ctx);
	return tee->supp.core_fops->release(inode, file);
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
	struct mitee_supp *supp = &tee->supp;
	const struct file_operations *ops = tee->supplicant->cdev.ops;

	if (!ops || !ops->open || !ops->release || !ops->unlocked_ioctl)
		return -EINVAL;
	/* Wrap only this unpublished device; leave the TEE core's ops untouched.
	 * Its compat_ptr_ioctl also reaches this unlocked_ioctl wrapper.
	 */
	supp->core_fops = ops;
	tee->supplicant->cdev.ops = &mitee_supp_fops;
	return 0;
}

int mitee_supp_open(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;
	int ret = 0;

	mutex_lock(&supp->lock);
	if (supp->closed || !READ_ONCE(tee->ready)) {
		ret = -ESHUTDOWN;
	} else if (supp->ctx) {
		ret = -EBUSY;
	} else {
		supp->ctx = ctx;
		ctx->cap_memref_null = true;
	}
	mutex_unlock(&supp->lock);
	return ret;
}

static void mitee_supp_abort_locked(struct mitee_supp *supp)
{
	struct mitee_supp_request *req, *next;
	int id;

	list_for_each_entry_safe(req, next, &supp->requests, link) {
		list_del(&req->link);
		req->queued = false;
		req->result = MITEE_COMMUNICATION;
		complete(&req->done);
	}
	idr_for_each_entry(&supp->ids, req, id) {
		idr_remove(&supp->ids, id);
		req->id = 0;
		req->result = MITEE_COMMUNICATION;
		complete(&req->done);
	}
	supp->sync_id = -1;
	supp->queued = 0;
	wake_up_all(&supp->wait);
}

void mitee_supp_release(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;

	mutex_lock(&supp->lock);
	if (supp->ctx == ctx) {
		supp->ctx = NULL;
		mitee_supp_abort_locked(supp);
	}
	mutex_unlock(&supp->lock);
}

void mitee_supp_cancel(struct mitee_supp *supp)
{
	mutex_lock(&supp->lock);
	supp->closed = true;
	mitee_supp_abort_locked(supp);
	mutex_unlock(&supp->lock);
}

static u32 mitee_supp_request_inner(struct mitee_supp *supp, u32 func, u32 count,
				  struct tee_param *params, struct tee_shm **allocated_shm,
				  struct tee_context *expected_ctx)
{
	struct mitee_supp_request *req;
	u32 ret;

	if (count > MITEE_SHM_MAX_PARAMS)
		return MITEE_RPC_BAD_PARAMETERS;
	req = kzalloc(sizeof(*req), GFP_KERNEL);
	if (!req)
		return MITEE_RPC_OUT_OF_MEMORY;
	init_completion(&req->done);
	req->params = params;
	req->count = count;
	req->func = func;
	req->shm_alloc = allocated_shm != NULL;
	mutex_lock(&supp->lock);
	if (!supp->ctx || supp->closed || (expected_ctx && supp->ctx != expected_ctx)) {
		mutex_unlock(&supp->lock);
		kfree(req);
		return MITEE_COMMUNICATION;
	}
	req->queued = true;
	list_add_tail(&req->link, &supp->requests);
	supp->queued++;
	wake_up_all(&supp->wait);
	mutex_unlock(&supp->lock);
	/* A delivered request retains worker params until ACK or connection teardown.
	 * Timing out a delivered request lets a late ACK touch freed worker memory.
	 */
	wait_for_completion_timeout(&req->done, msecs_to_jiffies(10000));
	mutex_lock(&supp->lock);
	if (req->queued) {
		list_del(&req->link);
		supp->queued--;
		ret = MITEE_COMMUNICATION;
	} else if (req->id) {
		mutex_unlock(&supp->lock);
		wait_for_completion(&req->done);
		mutex_lock(&supp->lock);
		ret = req->result;
	} else {
		ret = req->result;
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
		.u.value = { .a = 0, .b = size },
	};
	struct tee_shm *shm = NULL;
	u32 ret;

	ret = mitee_supp_request_inner(&tee->supp, 6, 1, &param, &shm, NULL);
	if (ret)
		return ERR_PTR(ret == MITEE_RPC_BAD_PARAMETERS ? -EINVAL : -ENOMEM);
	return shm ?: ERR_PTR(-EINVAL);
}

u32 mitee_supp_shm_free(struct mitee_tee *tee, struct tee_shm *shm)
{
	struct tee_param param = {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT,
		.u.value = { .a = 0, .b = tee_shm_get_id(shm) },
	};
	u32 ret;

	/* Unlike stock's put-before-request ordering, keep this reference until
	 * ACK. Check the pinned original context under the enqueue lock as well,
	 * so reconnect cannot send this ID to a different supplicant connection.
	 */
	ret = mitee_supp_request_inner(&tee->supp, 7, 1, &param, NULL, shm->ctx);
	tee_shm_put(shm);
	return ret;
}

int mitee_supp_recv(struct tee_context *ctx, u32 *func, u32 *count, struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;
	struct mitee_supp_request *req;
	u32 n, meta;
	int ret;

	/* Only the ioctl wrapper can release refs after params_to_supp() finishes. */
	if (!supp->receiving)
		return -EINVAL;
	/* Generic TEE recv does not release memrefs supplied in input. */
	for (n = 0; n < *count; n++) {
		if (tee_param_is_memref(params + n) && params[n].u.memref.shm)
			tee_shm_put(params[n].u.memref.shm);
	}
	if (!*count)
		return -EINVAL;
	for (n = 0; n < *count; n++)
		if (params[n].attr && (n || params[n].attr != TEE_IOCTL_PARAM_ATTR_META))
			return -EINVAL;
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
		if (!list_empty(&supp->requests))
			break;
		mutex_unlock(&supp->lock);
		ret = wait_event_interruptible(supp->wait, READ_ONCE(supp->closed) ||
					       READ_ONCE(supp->ctx) != ctx ||
					      READ_ONCE(supp->queued));
		if (ret)
			return ret;
	}
	req = list_first_entry(&supp->requests, struct mitee_supp_request, link);
	if (*count - meta < req->count) {
		ret = -EINVAL;
		goto unlock;
	}
	/* IDs never wrap or reset on reopen: stale asynchronous ACKs cannot
	 * complete an unrelated request after a disconnect.
	 */
	if (supp->next_id == INT_MAX) {
		ret = -ENOSPC;
		goto unlock;
	}
	req->id = idr_alloc(&supp->ids, req, supp->next_id, INT_MAX, GFP_KERNEL);
	if (req->id < 0) {
		ret = req->id;
		req->id = 0;
		goto unlock;
	}
	supp->next_id = req->id + 1;
	list_del(&req->link);
	supp->queued--;
	req->queued = false;
	if (meta) {
		params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT | TEE_IOCTL_PARAM_ATTR_META;
		params[0].u.value.a = req->id;
		params[0].u.value.b = 0;
		params[0].u.value.c = 0;
	} else {
		supp->sync_id = req->id;
	}
	memcpy(params + meta, req->params, req->count * sizeof(*params));
	for (n = 0; n < req->count; n++) {
		struct tee_shm *shm = req->params[n].u.memref.shm;

		if (tee_param_is_memref(req->params + n) && shm) {
			refcount_inc(&shm->refcount);
			supp->recv_shm[supp->recv_count++] = shm;
		}
	}
	*count = req->count + meta;
	*func = req->func;
	ret = 0;
unlock:
	mutex_unlock(&supp->lock);
	return ret;
}

int mitee_supp_send(struct tee_context *ctx, u32 result, u32 count, struct tee_param *params)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_supp *supp = &tee->supp;
	struct mitee_supp_request *req;
	u32 meta = 0, n;
	int id, ret = -EINVAL;

	mutex_lock(&supp->lock);
	if (supp->closed || supp->ctx != ctx) {
		ret = -ESHUTDOWN;
		goto unlock;
	}
	id = supp->sync_id;
	if (id == -1) {
		if (!count || params[0].attr != (TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT |
						       TEE_IOCTL_PARAM_ATTR_META) ||
		    !params[0].u.value.a || params[0].u.value.a >= INT_MAX)
			goto unlock;
		id = params[0].u.value.a;
		meta = 1;
	}
	req = idr_find(&supp->ids, id);
	if (!req) {
		ret = -ENOENT;
		goto unlock;
	}
	if (count - meta != req->count)
		goto unlock;
	for (n = 0; n < req->count; n++)
		if (params[n + meta].attr != req->params[n].attr)
			goto unlock;
	if (req->shm_alloc && result == MITEE_RPC_SUCCESS) {
		u64 id = params[meta].u.value.c;
		struct tee_shm *shm;

		/* Resolve and pin the result before releasing the connection lock.
		 * Looking it up after wakeup could resolve a recycled ID in a new
		 * supplicant context following a disconnect.
		 */
		shm = id && id <= INT_MAX ? tee_shm_get_from_id(ctx, id) : ERR_PTR(-EINVAL);
		if (IS_ERR(shm))
			result = MITEE_RPC_BAD_PARAMETERS;
		else
			req->allocated_shm = shm;
	}
	for (n = 0; n < req->count; n++) {
		u64 type = req->params[n].attr;

		if (type == TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT ||
		    type == TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT)
			req->params[n].u.value = params[n + meta].u.value;
		else if (type == TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT ||
			 type == TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT)
			req->params[n].u.memref.size = params[n + meta].u.memref.size;
	}
	idr_remove(&supp->ids, id);
	req->id = 0;
	supp->sync_id = -1;
	req->result = result;
	complete(&req->done);
	ret = 0;
unlock:
	mutex_unlock(&supp->lock);
	return ret;
}
