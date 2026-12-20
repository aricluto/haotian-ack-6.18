/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TUI_SHM_H
#define _MITEE_TUI_SHM_H
#include <linux/idr.h>
#include <linux/mutex.h>
#include <linux/refcount.h>
#include <linux/types.h>

struct mitee_tui_shm {
	refcount_t refs;
	void *buffer;
	size_t size;
	int id;
};

struct mitee_tui_shm_pool {
	struct mutex lock;
	struct idr ids;
	bool closed;
};

void mitee_tui_shm_init(struct mitee_tui_shm_pool *pool);
void mitee_tui_shm_put(struct mitee_tui_shm *shm);
struct mitee_tui_shm *mitee_tui_shm_alloc(struct mitee_tui_shm_pool *pool,
					  u64 size);
struct mitee_tui_shm *mitee_tui_shm_get(struct mitee_tui_shm_pool *pool,
					int id);
int mitee_tui_shm_remove(struct mitee_tui_shm_pool *pool, int id);
void mitee_tui_shm_retire(struct mitee_tui_shm_pool *pool,
			  struct mitee_tui_shm *shm);
void mitee_tui_shm_close(struct mitee_tui_shm_pool *pool);
bool mitee_tui_shm_range(struct mitee_tui_shm *shm, unsigned long offset,
			 unsigned long pages);

#endif
