/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MEMORY_H
#define _MITEE_MEMORY_H
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/refcount.h>
#include <linux/scatterlist.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include <linux/workqueue.h>

struct mitee_shm_registry;
struct mitee_tee;

struct mitee_vm_backing {
	struct list_head pending;
	refcount_t refs;
	struct tee_context *ctx;
	void *addr;
	size_t size;
	bool closing;
};

struct mitee_memory {
	struct list_head link;
	struct work_struct work;
	struct mitee_shm_registry *registry;
	struct tee_shm *shm;
	struct sg_table sg;
	struct page **pages;
	size_t count;
	u32 handle;
	u16 self_vmid;
	u16 peer_vmid;
	u8 registered;
	bool assigned;
	bool shared;
	bool retired;
	bool notify;
	bool release_folio;
	bool uncertain;
	bool rpc_owned;
	u32 rpc_type;
	struct mitee_vm_backing *owned_vm;
};

struct mitee_shm_registry {
	struct mutex lock;
	struct list_head entries;
	struct list_head pending_vm;
	void *tee;
	struct workqueue_struct *reclaim_wq;
	bool closed;
};

int mitee_memory_init(struct mitee_tee *tee);
int mitee_memory_close(struct mitee_shm_registry *reg);
struct tee_shm *mitee_memory_alloc_owned(struct tee_context *ctx, size_t size);
int mitee_memory_track(void *data, struct tee_shm *shm);
void mitee_memory_untrack(void *data, struct tee_shm *shm);
int mitee_memory_register(struct tee_context *ctx, struct tee_shm *shm,
			  struct page **pages, size_t num_pages,
			  unsigned long start);
struct tee_shm *mitee_memory_get(struct mitee_shm_registry *reg, u64 id, bool by_handle);
int mitee_memory_unregister(struct tee_context *ctx, struct tee_shm *shm);
void mitee_memory_free(struct mitee_memory *mem);
void mitee_vm_backing_put(struct mitee_vm_backing *backing);
int mitee_memory_rpc_add(struct mitee_shm_registry *reg, struct tee_shm *shm, u32 type);
struct tee_shm *mitee_memory_rpc_take(struct mitee_shm_registry *reg, u64 shm_raw, u32 type);
int mitee_memory_reclaim(struct mitee_shm_registry *reg, struct mitee_memory *mem);
void mitee_memory_reclaim_work(struct work_struct *work);

#endif
