// SPDX-License-Identifier: GPL-2.0-only
/* Stock init .text 0x1384..0x13c8, 0x1630..0x1660; Linux 6.6 pool API. */
#include <linux/err.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/overflow.h>
#include <linux/slab.h>
#include "mitee_shm_pool.h"
#include "mitee_msgq_transport.h"

#define MITEE_SHM_PRIVATE_SIZE 4096U

struct mitee_shm_pool {
	struct tee_shm_pool pool;
	struct tee_shm_pool *private;
	struct tee_shm_pool *public;
	int (*track)(void *data, struct tee_shm *shm);
	void (*untrack)(void *data, struct tee_shm *shm);
	void *data;
};

static struct tee_shm_pool *mitee_shm_subpool(struct tee_shm_pool *pool,
					      struct tee_shm *shm)
{
	struct mitee_shm_pool *split = pool->private_data;

	return shm->flags & TEE_SHM_PRIV ? split->private : split->public;
}

static int mitee_shm_pool_alloc(struct tee_shm_pool *pool, struct tee_shm *shm,
				size_t size, size_t align)
{
	struct tee_shm_pool *subpool = mitee_shm_subpool(pool, shm);
	struct mitee_shm_pool *split = pool->private_data;
	int ret;

	/* The reserved allocator clears DYNAMIC and zeroes the allocated area. */
	ret = subpool->ops->alloc(subpool, shm, size, align);
	if (!ret && split->track) {
		ret = split->track(split->data, shm);
		if (ret)
			subpool->ops->free(subpool, shm);
	}
	return ret;
}

static void mitee_shm_pool_free(struct tee_shm_pool *pool, struct tee_shm *shm)
{
	struct tee_shm_pool *subpool = mitee_shm_subpool(pool, shm);
	struct mitee_shm_pool *split = pool->private_data;

	if (split->untrack)
		split->untrack(split->data, shm);
	subpool->ops->free(subpool, shm);
}

static void mitee_shm_pool_destroy(struct tee_shm_pool *pool)
{
	struct mitee_shm_pool *split = pool->private_data;

	tee_shm_pool_free(split->public);
	tee_shm_pool_free(split->private);
	kfree(split);
}

static const struct tee_shm_pool_ops mitee_shm_pool_ops = {
	.alloc = mitee_shm_pool_alloc,
	.free = mitee_shm_pool_free,
	.destroy_pool = mitee_shm_pool_destroy,
};

struct tee_shm_pool *mitee_shm_pool_create(u64 pa, u64 backing_size,
					   void **mapping)
{
	struct mitee_shm_pool *split;
	void *va;
	u64 end;
	int ret;

	/* This stock ABI partitions memory at 4 KiB; larger page kernels differ. */
	if (PAGE_SIZE != MITEE_SHM_PRIVATE_SIZE)
		return ERR_PTR(-EOPNOTSUPP);
	if (!mapping || !pa || !IS_ALIGNED(pa, PAGE_SIZE) ||
	    !IS_ALIGNED(backing_size, PAGE_SIZE) ||
	    backing_size < MITEE_MSGQ_STATIC_SIZE ||
	    check_add_overflow(pa, backing_size - 1, &end) ||
	    end != (phys_addr_t)end)
		return ERR_PTR(-EINVAL);
	split = kzalloc(sizeof(*split), GFP_KERNEL);
	if (!split)
		return ERR_PTR(-ENOMEM);
	va = memremap(pa, MITEE_MSGQ_STATIC_SIZE, MEMREMAP_WB);
	if (!va) {
		ret = -ENOMEM;
		goto free;
	}
	split->private = tee_shm_pool_alloc_res_mem((unsigned long)va, pa,
						    MITEE_SHM_PRIVATE_SIZE, 3);
	if (IS_ERR(split->private)) {
		ret = PTR_ERR(split->private);
		goto unmap;
	}
	split->public = tee_shm_pool_alloc_res_mem((unsigned long)va + MITEE_SHM_PRIVATE_SIZE,
						   pa + MITEE_SHM_PRIVATE_SIZE,
						   MITEE_MSGQ_STATIC_SIZE - MITEE_SHM_PRIVATE_SIZE,
						   PAGE_SHIFT);
	if (IS_ERR(split->public)) {
		ret = PTR_ERR(split->public);
		tee_shm_pool_free(split->private);
		goto unmap;
	}
	split->pool.ops = &mitee_shm_pool_ops;
	split->pool.private_data = split;
	*mapping = va;
	return &split->pool;
unmap:
	memunmap(va);
free:
	kfree(split);
	return ERR_PTR(ret);
}

void mitee_shm_pool_set_tracker(struct tee_shm_pool *pool,
				int (*track)(void *, struct tee_shm *),
			       void (*untrack)(void *, struct tee_shm *), void *data)
{
	struct mitee_shm_pool *split = pool->private_data;

	split->track = track;
	split->untrack = untrack;
	split->data = data;
}
