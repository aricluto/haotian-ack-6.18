// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/idr.h>
#include <linux/module.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include "mitee_tui_shm.h"

void mitee_tui_shm_init(struct mitee_tui_shm_pool *pool)
{
	mutex_init(&pool->lock);
	idr_init(&pool->ids);
	pool->closed = false;
}

void mitee_tui_shm_put(struct mitee_tui_shm *shm)
{
	if (!shm)
		return;
	if (refcount_dec_and_test(&shm->refs)) {
		vfree(shm->buffer);
		kfree(shm);
	}
}

struct mitee_tui_shm *mitee_tui_shm_alloc(struct mitee_tui_shm_pool *pool,
					  u64 size)
{
	struct mitee_tui_shm *shm;
	u64 rounded;
	int id;

	if (!size || size > 0x4000000UL)
		return ERR_PTR(-EINVAL);
	rounded = size + 4095;
	if (rounded < 0x1000)
		return ERR_PTR(-EINVAL);
	shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm)
		return ERR_PTR(-ENOMEM);
	refcount_set(&shm->refs, 1);
	shm->size = rounded & ~0xfffULL;
	shm->buffer = vmalloc_user(shm->size);
	if (!shm->buffer) {
		mitee_tui_shm_put(shm);
		return ERR_PTR(-ENOMEM);
	}
	mutex_lock(&pool->lock);
	if (pool->closed) {
		mutex_unlock(&pool->lock);
		mitee_tui_shm_put(shm);
		return ERR_PTR(-ESHUTDOWN);
	}
	id = idr_alloc(&pool->ids, shm, 1, 0, GFP_KERNEL);
	if (id < 1) {
		mutex_unlock(&pool->lock);
		mitee_tui_shm_put(shm);
		return ERR_PTR(id < 0 ? id : -EPROTO);
	}
	shm->id = id;
	refcount_inc(&shm->refs);
	mutex_unlock(&pool->lock);
	return shm;
}

struct mitee_tui_shm *mitee_tui_shm_get(struct mitee_tui_shm_pool *pool,
					int id)
{
	struct mitee_tui_shm *shm = NULL;

	mutex_lock(&pool->lock);
	if (id >= 1 && !pool->closed) {
		shm = idr_find(&pool->ids, id);
		if (shm)
			refcount_inc(&shm->refs);
	}
	mutex_unlock(&pool->lock);
	return shm;
}

int mitee_tui_shm_remove(struct mitee_tui_shm_pool *pool, int id)
{
	struct mitee_tui_shm *shm;
	int ret;

	mutex_lock(&pool->lock);
	ret = pool->closed ? -ESHUTDOWN : -EINVAL;
	if (id < 1 || pool->closed)
		goto out_unlock;
	shm = idr_find(&pool->ids, id);
	if (!shm)
		goto out_unlock;
	idr_remove(&pool->ids, id);
	mutex_unlock(&pool->lock);
	mitee_tui_shm_put(shm);
	return 0;
out_unlock:
	mutex_unlock(&pool->lock);
	return ret;
}

void mitee_tui_shm_retire(struct mitee_tui_shm_pool *pool,
			  struct mitee_tui_shm *shm)
{
	mutex_lock(&pool->lock);
	if (pool->closed || idr_find(&pool->ids, shm->id) != shm) {
		mutex_unlock(&pool->lock);
		return;
	}
	idr_remove(&pool->ids, shm->id);
	mutex_unlock(&pool->lock);
	mitee_tui_shm_put(shm);
}

void mitee_tui_shm_close(struct mitee_tui_shm_pool *pool)
{
	struct mitee_tui_shm *shm;
	int id = 0;

	mutex_lock(&pool->lock);
	if (!pool->closed) {
		pool->closed = true;
		shm = idr_get_next(&pool->ids, &id);
		while (shm) {
			idr_remove(&pool->ids, id);
			mitee_tui_shm_put(shm);
			if (id == INT_MAX)
				break;
			id++;
			shm = idr_get_next(&pool->ids, &id);
		}
		idr_destroy(&pool->ids);
	}
	mutex_unlock(&pool->lock);
}

bool mitee_tui_shm_range(struct mitee_tui_shm *shm, unsigned long offset,
			 unsigned long pages)
{
	unsigned long total;

	if (!pages)
		return false;
	total = shm->size >> 12;
	if (total <= offset)
		return false;
	return pages <= total - offset;
}

