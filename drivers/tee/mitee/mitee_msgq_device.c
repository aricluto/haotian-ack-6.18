// SPDX-License-Identifier: GPL-2.0-only
/* Stock probe/TEE publication recovered through explicit Linux 6.6 ownership. */
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/string.h>
#include "mitee_msgq_device.h"
#include "mitee_shm_pool.h"

int mitee_msgq_device_init(struct mitee_msgq_device *ctx)
{
	if (!ctx)
		return -EINVAL;
	memset(ctx, 0, sizeof(*ctx));
	mutex_init(&ctx->lock);
	mitee_msgq_owner_init(&ctx->owner);
	ctx->initialized = true;
	return 0;
}

static int mitee_msgq_device_close_locked(struct mitee_msgq_device *ctx)
{
	int ret;

	/* Cancel transport users before TEE unregister waits for open files/SHM. */
	mitee_msgq_owner_quiesce(&ctx->owner);
	if (ctx->stop_users) {
		ctx->stop_users(ctx->driver_data);
		ctx->stop_users = NULL;
	}
	tee_device_unregister(ctx->supp);
	ctx->supp = NULL;
	tee_device_unregister(ctx->client);
	ctx->client = NULL;
	ret = mitee_msgq_owner_close(&ctx->owner);
	ctx->cleanup_error = ret;
	if (ret)
		return ret;
	if (ctx->pool) {
		tee_shm_pool_free(ctx->pool);
		ctx->pool = NULL;
	}
	if (ctx->mapping) {
		memunmap(ctx->mapping);
		ctx->mapping = NULL;
	}
	if (ctx->dev) {
		put_device(ctx->dev);
		ctx->dev = NULL;
	}
	ctx->driver_data = NULL;
	return 0;
}

static bool mitee_msgq_client_ops_valid(const struct tee_desc *desc)
{
	const struct tee_driver_ops *ops;

	if (!desc || !desc->name || !desc->owner ||
	    (desc->flags & TEE_DESC_PRIVILEGED) || !desc->ops)
		return false;
	ops = desc->ops;
	return ops->get_version && ops->open && ops->release &&
		ops->open_session && ops->close_session && ops->invoke_func &&
		ops->cancel_req && ops->shm_register && ops->shm_unregister;
}

static bool mitee_msgq_supp_ops_valid(const struct tee_desc *desc)
{
	const struct tee_driver_ops *ops;

	if (!desc || !desc->name || !desc->owner ||
	    !(desc->flags & TEE_DESC_PRIVILEGED) || !desc->ops)
		return false;
	ops = desc->ops;
	return ops->get_version && ops->open && ops->release &&
		ops->supp_recv && ops->supp_send && ops->shm_register &&
		ops->shm_unregister;
}

int mitee_msgq_device_open(struct mitee_msgq_device *ctx, struct device *dev,
			   const struct tee_desc *client,
			   const struct tee_desc *supp, void *driver_data,
			   void (*stop_users)(void *driver_data))
{
	struct mitee_msgq_platform_config config;
	struct tee_device *teedev;
	struct tee_shm_pool *pool;
	int ret;

	if (!ctx || !ctx->initialized || !dev || !stop_users ||
	    !mitee_msgq_client_ops_valid(client) ||
	    !mitee_msgq_supp_ops_valid(supp))
		return -EINVAL;
	mutex_lock(&ctx->lock);
	if (ctx->dev) {
		ret = -EBUSY;
		goto out;
	}
	ret = mitee_msgq_platform_parse(dev->of_node, &config);
	if (ret)
		goto out;
	ctx->dev = get_device(dev);
	if (!ctx->dev) {
		ret = -ENODEV;
		goto out;
	}
	ctx->driver_data = driver_data;
	ctx->stop_users = stop_users;
	pool = mitee_shm_pool_create(config.pa, config.size, &ctx->mapping);
	if (IS_ERR(pool)) {
		ret = PTR_ERR(pool);
		goto unwind;
	}
	ctx->pool = pool;
	ret = mitee_msgq_owner_open(&ctx->owner, &config);
	if (ret)
		goto unwind;
	teedev = tee_device_alloc(client, dev, pool, driver_data);
	if (IS_ERR(teedev)) {
		ret = PTR_ERR(teedev);
		goto unwind;
	}
	ctx->client = teedev;
	teedev = tee_device_alloc(supp, dev, pool, driver_data);
	if (IS_ERR(teedev)) {
		ret = PTR_ERR(teedev);
		goto unwind;
	}
	ctx->supp = teedev;
	ret = tee_device_register(ctx->client);
	if (ret)
		goto unwind;
	ret = tee_device_register(ctx->supp);
	if (ret)
		goto unwind;
	goto out;
unwind:
	/* Keep the original error; failed cleanup retains ctx, mapping and dev. */
	mitee_msgq_device_close_locked(ctx);
out:
	mutex_unlock(&ctx->lock);
	return ret;
}

int mitee_msgq_device_close(struct mitee_msgq_device *ctx)
{
	int ret;

	if (!ctx || !ctx->initialized)
		return -EINVAL;
	mutex_lock(&ctx->lock);
	ret = mitee_msgq_device_close_locked(ctx);
	mutex_unlock(&ctx->lock);
	return ret;
}
