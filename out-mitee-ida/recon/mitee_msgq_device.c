// SPDX-License-Identifier: GPL-2.0-only
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "mitee_msgq_device.h"

extern struct tee_shm_pool *mitee_shm_pool_create(u64 base, u64 size, void **mapping);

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

int mitee_msgq_device_open(struct mitee_msgq_device *ctx, struct device *dev,
			   const struct tee_desc *client_desc,
			   const struct tee_desc *supp_desc,
			   void *driver_data, void (*stop_users)(void *))
{
	const struct tee_driver_ops *cops, *sops;
	struct mitee_msgq_platform_config cfg = {};
	struct device *held_dev;
	struct tee_shm_pool *pool;
	struct tee_device *teedev;
	int ret;

	if (!ctx)
		return -EINVAL;
	if (!client_desc || !supp_desc || !dev || !stop_users || !ctx->initialized)
		return -EINVAL;
	cops = client_desc->ops;
	if (!client_desc->name || !client_desc->owner ||
	    (client_desc->flags & TEE_DESC_PRIVILEGED) || !cops ||
	    !cops->get_version || !cops->open || !cops->release ||
	    !cops->open_session || !cops->close_session || !cops->invoke_func ||
	    !cops->cancel_req || !cops->shm_register || !cops->shm_unregister)
		return -EINVAL;
	sops = supp_desc->ops;
	if (!supp_desc->name || !supp_desc->owner ||
	    !(supp_desc->flags & TEE_DESC_PRIVILEGED) || !sops ||
	    !sops->get_version || !sops->open || !sops->release ||
	    !sops->supp_recv || !sops->supp_send ||
	    !sops->shm_register || !sops->shm_unregister)
		return -EINVAL;
	mutex_lock(&ctx->lock);
	if (ctx->dev) {
		ret = -EBUSY;
		goto out_unlock;
	}
	ret = mitee_msgq_platform_parse(dev->of_node, &cfg);
	if (ret)
		goto out_unlock;
	held_dev = get_device(dev);
	ctx->dev = held_dev;
	if (!held_dev) {
		ret = -ENODEV;
		goto out_unlock;
	}
	ctx->driver_data = driver_data;
	ctx->stop_users = stop_users;
	pool = mitee_shm_pool_create(cfg.base, cfg.size, &ctx->mapping);
	if (IS_ERR(pool)) {
		ret = PTR_ERR(pool);
		mitee_msgq_device_close_locked(ctx);
		goto out_unlock;
	}
	ctx->shm_pool = pool;
	ret = mitee_msgq_owner_open(&ctx->owner, &cfg);
	if (ret) {
		mitee_msgq_device_close_locked(ctx);
		goto out_unlock;
	}
	teedev = tee_device_alloc(client_desc, dev, pool, driver_data);
	if (IS_ERR(teedev)) {
		ret = PTR_ERR(teedev);
		mitee_msgq_device_close_locked(ctx);
		goto out_unlock;
	}
	ctx->client = teedev;
	teedev = tee_device_alloc(supp_desc, dev, pool, driver_data);
	if (IS_ERR(teedev)) {
		ret = PTR_ERR(teedev);
		mitee_msgq_device_close_locked(ctx);
		goto out_unlock;
	}
	ctx->supp = teedev;
	ret = tee_device_register(ctx->client);
	if (ret) {
		mitee_msgq_device_close_locked(ctx);
		goto out_unlock;
	}
	ret = tee_device_register(ctx->supp);
	if (ret) {
		mitee_msgq_device_close_locked(ctx);
		goto out_unlock;
	}
	ret = 0;
out_unlock:
	mutex_unlock(&ctx->lock);
	return ret;
}

int mitee_msgq_device_close_locked(struct mitee_msgq_device *ctx)
{
	int ret;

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
	if (!ret) {
		if (ctx->shm_pool) {
			if (ctx->shm_pool->ops && ctx->shm_pool->ops->destroy_pool)
				ctx->shm_pool->ops->destroy_pool(ctx->shm_pool);
			ctx->shm_pool = NULL;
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
	}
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

