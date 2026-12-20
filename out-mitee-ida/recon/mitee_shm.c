// SPDX-License-Identifier: GPL-2.0-only
#include <linux/atomic.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/tee_core.h>
#include <linux/unaligned.h>
#include "mitee_shm.h"

int mitee_shm_pool_alloc(struct tee_shm_pool *pool, struct tee_shm *shm,
			 size_t size, size_t align);
void mitee_shm_pool_free(struct tee_shm_pool *pool, struct tee_shm *shm);
void mitee_shm_pool_destroy(struct tee_shm_pool *pool);

static const struct tee_shm_pool_ops mitee_shm_pool_ops = {
	.alloc = mitee_shm_pool_alloc,
	.free = mitee_shm_pool_free,
	.destroy_pool = mitee_shm_pool_destroy,
};

struct tee_shm_pool *mitee_shm_pool_create(u64 base, u64 size, void **mapping)
{
	struct mitee_shm_pool *mp;
	struct tee_shm_pool *private_pool, *public_pool;
	void *vaddr;

	if (!base || (base & 0xfff) || !mapping || size < 0x200000 ||
	    (size & 0xfff) || base + size - 1 < base)
		return ERR_PTR(-EINVAL);
	mp = kzalloc(sizeof(*mp), GFP_KERNEL);
	if (!mp)
		return ERR_PTR(-ENOMEM);
	vaddr = memremap(base, 0x200000, MEMREMAP_WB);
	if (!vaddr) {
		kfree(mp);
		return ERR_PTR(-ENOMEM);
	}
	private_pool = tee_shm_pool_alloc_res_mem((unsigned long)vaddr, base,
						4096, 3);
	if (IS_ERR_OR_NULL(private_pool)) {
		memunmap(vaddr);
		kfree(mp);
		return private_pool ? private_pool : ERR_PTR(-ENOMEM);
	}
	public_pool = tee_shm_pool_alloc_res_mem((unsigned long)vaddr + 4096,
						base + 4096, 2093056, 12);
	if (IS_ERR_OR_NULL(public_pool)) {
		if (private_pool->ops && private_pool->ops->destroy_pool)
			private_pool->ops->destroy_pool(private_pool);
		memunmap(vaddr);
		kfree(mp);
		return public_pool ? public_pool : ERR_PTR(-ENOMEM);
	}
	mp->private_pool = private_pool;
	mp->public_pool = public_pool;
	mp->base.ops = &mitee_shm_pool_ops;
	mp->base.private_data = mp;
	*mapping = vaddr;
	return &mp->base;
}

void mitee_shm_pool_set_tracker(struct tee_shm_pool *pool,
				int (*track)(void *data, struct tee_shm *shm),
				void (*untrack)(void *data, struct tee_shm *shm),
				void *data)
{
	struct mitee_shm_pool *mp = pool->private_data;

	mp->track = track;
	mp->untrack = untrack;
	mp->data = data;
}

int mitee_shm_pool_alloc(struct tee_shm_pool *pool, struct tee_shm *shm,
			 size_t size, size_t align)
{
	struct mitee_shm_pool *mp = pool->private_data;
	struct tee_shm_pool *target;
	int ret;

	target = (shm->flags & TEE_SHM_PRIV) ? mp->private_pool : mp->public_pool;
	ret = target->ops->alloc(target, shm, size, align);
	if (!ret && mp->track) {
		ret = mp->track(mp->data, shm);
		if (ret)
			target->ops->free(target, shm);
	}
	return ret;
}

void mitee_shm_pool_free(struct tee_shm_pool *pool, struct tee_shm *shm)
{
	struct mitee_shm_pool *mp = pool->private_data;
	struct tee_shm_pool *target;

	target = (shm->flags & TEE_SHM_PRIV) ? mp->private_pool : mp->public_pool;
	if (mp->untrack)
		mp->untrack(mp->data, shm);
	target->ops->free(target, shm);
}

void mitee_shm_pool_destroy(struct tee_shm_pool *pool)
{
	struct mitee_shm_pool *mp = pool->private_data;

	if (mp->public_pool && mp->public_pool->ops &&
	    mp->public_pool->ops->destroy_pool)
		mp->public_pool->ops->destroy_pool(mp->public_pool);
	if (mp->private_pool && mp->private_pool->ops &&
	    mp->private_pool->ops->destroy_pool)
		mp->private_pool->ops->destroy_pool(mp->private_pool);
	kfree(mp);
}

int mitee_shm_pack(struct shm_mem_msg *dest, u32 a2, u32 a3,
		   const struct optee_msg_arg *src, size_t len)
{
	struct timespec64 ts = {};
	u32 n;
	size_t payload;

	if (!dest || !src || len < 32)
		return -EINVAL;
	if (((a3 - 1) & 0x7ffffffe) != 0)
		return -EINVAL;
	n = src->num_params;
	if (n > 6)
		return -EINVAL;
	payload = 32 * (size_t)n + 32;
	if (len < payload)
		return -EMSGSIZE;
	memset((u8 *)dest + 16, 0, 240);
	*(u64 *)((u8 *)dest + 0) = 0x100004D49ULL;
	*(u64 *)((u8 *)dest + 8) = 0;
	*(u32 *)((u8 *)dest + 12) = a2;
	*(u32 *)((u8 *)dest + 16) = a3;
	memcpy((u8 *)dest + 20, src, payload);
	ktime_get_real_ts64(&ts);
	put_unaligned_le64((u64)ts.tv_sec, (u8 *)dest + 244);
	return 0;
}

int mitee_shm_unpack(const struct shm_mem_msg *msg, u32 *a2, u32 *a3,
		     struct optee_msg_arg *dest, size_t len)
{
	u32 n, type;
	size_t payload;

	if (!msg || !a2 || !a3 || !dest || len < 32)
		return -EINVAL;
	if (((const u32 *)msg)[0] != 19785 || ((const u32 *)msg)[1] != 1)
		return -EPROTO;
	type = ((const u32 *)msg)[4];
	if (((type - 1) & 0x7ffffffe) != 0)
		return -EPROTO;
	n = ((const u32 *)msg)[12];
	if (n > 6)
		return -EPROTO;
	payload = 32 * (size_t)n + 32;
	if (len < payload)
		return -EMSGSIZE;
	memcpy(dest, (const u8 *)msg + 20, payload);
	*a2 = ((const u32 *)msg)[3];
	*a3 = type;
	return 0;
}

int mitee_shm_enqueue(struct mitee_msg_ringbuf *ring,
		      const struct shm_mem_msg *msg)
{
	struct shm_mem_desc *desc;
	u64 head, tail, next;
	int ret = 0;

	if (!ring || !ring->desc || !ring->buf || !msg)
		return -EINVAL;
	mutex_lock(&ring->lock);
	desc = ring->desc;
	if (READ_ONCE(desc->size) != 16) {
		ret = -EPROTO;
		goto out;
	}
	head = READ_ONCE(desc->head);
	tail = smp_load_acquire(&desc->tail);
	if (head > 15 || tail > 15) {
		ret = -EPROTO;
		goto out;
	}
	next = (head + 1) & 15;
	if (next == tail) {
		ret = -EBUSY;
		goto out;
	}
	memcpy((u8 *)ring->buf + (head << 8), msg, 256);
	smp_store_release(&desc->head, next);
out:
	mutex_unlock(&ring->lock);
	return ret;
}

int mitee_shm_dequeue(struct mitee_msg_ringbuf *ring,
		      struct shm_mem_msg *msg)
{
	struct shm_mem_desc *desc;
	u64 head, tail;
	int ret = 0;

	if (!ring || !ring->desc || !ring->buf || !msg)
		return -EINVAL;
	mutex_lock(&ring->lock);
	desc = ring->desc;
	if (READ_ONCE(desc->size) != 16) {
		ret = -EPROTO;
		goto out;
	}
	head = smp_load_acquire(&desc->head);
	tail = READ_ONCE(desc->tail);
	if (head > 15 || tail > 15) {
		ret = -EPROTO;
		goto out;
	}
	if (head == tail) {
		ret = -ENODATA;
		goto out;
	}
	memcpy(msg, (u8 *)ring->buf + (tail << 8), 256);
	memset((u8 *)ring->buf + (tail << 8), 0, 256);
	smp_store_release(&desc->tail, (tail + 1) & 15);
out:
	mutex_unlock(&ring->lock);
	return ret;
}

