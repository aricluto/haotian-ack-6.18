/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TUI_SHM_H
#define _MITEE_TUI_SHM_H

#include <linux/idr.h>
#include <linux/mutex.h>
#include <linux/refcount.h>

struct mitee_tui_shm {
	refcount_t refs;
	void *buffer;
	size_t size;
	int id;
};

struct mitee_tui_shm_pool {
	struct mutex lock; /* IDR membership, lookup pins and close. */
	struct idr ids;
	bool closed;
};

void mitee_tui_shm_init(struct mitee_tui_shm_pool *pool);
/* Allocation returns a caller pin in addition to the registry reference. */
struct mitee_tui_shm *mitee_tui_shm_alloc(struct mitee_tui_shm_pool *pool, u64 size);
struct mitee_tui_shm *mitee_tui_shm_get(struct mitee_tui_shm_pool *pool, int id);
void mitee_tui_shm_put(struct mitee_tui_shm *shm);
int mitee_tui_shm_remove(struct mitee_tui_shm_pool *pool, int id);
/* Drop this pinned object only if it still owns its ID (never a reused ID). */
void mitee_tui_shm_retire(struct mitee_tui_shm_pool *pool, struct mitee_tui_shm *shm);
void mitee_tui_shm_close(struct mitee_tui_shm_pool *pool);
/* Range helper shared by mmap and the instruction-derived tests. */
bool mitee_tui_shm_range(struct mitee_tui_shm *shm, unsigned long offset,
			 unsigned long pages);
#endif
