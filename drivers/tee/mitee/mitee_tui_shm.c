// SPDX-License-Identifier: GPL-2.0-only
/* Stock font SHM uses vmalloc_user and an IDR, not secure display memory. */
#include <linux/err.h>
#include <linux/limits.h>
#include <linux/mm.h>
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
	if (shm && refcount_dec_and_test(&shm->refs)) {
		vfree(shm->buffer);
		kfree(shm);
	}
}

struct mitee_tui_shm *mitee_tui_shm_alloc(struct mitee_tui_shm_pool *pool, u64 size)
{
	struct mitee_tui_shm *shm;
	int ret;

	if (!size || size > SIZE_MAX - (PAGE_SIZE - 1))
		return ERR_PTR(-EINVAL);
	shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm)
		return ERR_PTR(-ENOMEM);
	refcount_set(&shm->refs, 1);
	shm->size = PAGE_ALIGN((size_t)size);
	shm->buffer = vmalloc_user(shm->size);
	if (!shm->buffer) {
		ret = -ENOMEM;
		goto fail;
	}
	mutex_lock(&pool->lock);
	ret = pool->closed ? -ESHUTDOWN : idr_alloc(&pool->ids, shm, 1, 0, GFP_KERNEL);
	if (ret > 0) {
		shm->id = ret;
		refcount_inc(&shm->refs);
	}
	mutex_unlock(&pool->lock);
	if (ret < 0)
		goto fail;
	return shm;
fail:
	mitee_tui_shm_put(shm);
	return ERR_PTR(ret);
}

struct mitee_tui_shm *mitee_tui_shm_get(struct mitee_tui_shm_pool *pool, int id)
{
	struct mitee_tui_shm *shm = NULL;

	mutex_lock(&pool->lock);
	if (!pool->closed && id > 0) {
		shm = idr_find(&pool->ids, id);
		if (shm)
			refcount_inc(&shm->refs);
	}
	mutex_unlock(&pool->lock);
	return shm;
}

int mitee_tui_shm_remove(struct mitee_tui_shm_pool *pool, int id)
{
	struct mitee_tui_shm *shm = NULL;
	int ret;

	mutex_lock(&pool->lock);
	ret = pool->closed ? -ESHUTDOWN : -EINVAL;
	if (!pool->closed && id > 0) {
		shm = idr_find(&pool->ids, id);
		if (shm) {
			idr_remove(&pool->ids, id);
			ret = 0;
		}
	}
	mutex_unlock(&pool->lock);
	mitee_tui_shm_put(shm);
	return ret;
}

void mitee_tui_shm_retire(struct mitee_tui_shm_pool *pool, struct mitee_tui_shm *shm)
{
	bool removed = false;

	mutex_lock(&pool->lock);
	if (!pool->closed && idr_find(&pool->ids, shm->id) == shm) {
		idr_remove(&pool->ids, shm->id);
		removed = true;
	}
	mutex_unlock(&pool->lock);
	if (removed)
		mitee_tui_shm_put(shm);
}

void mitee_tui_shm_close(struct mitee_tui_shm_pool *pool)
{
	struct mitee_tui_shm *shm;
	int id;

	mutex_lock(&pool->lock);
	if (!pool->closed) {
		pool->closed = true;
		idr_for_each_entry(&pool->ids, shm, id) {
			idr_remove(&pool->ids, id);
			mitee_tui_shm_put(shm);
		}
		idr_destroy(&pool->ids);
	}
	mutex_unlock(&pool->lock);
}

bool mitee_tui_shm_range(struct mitee_tui_shm *shm, unsigned long offset,
			 unsigned long pages)
{
	unsigned long total = shm->size >> PAGE_SHIFT;

	return pages && offset < total && pages <= total - offset;
}
