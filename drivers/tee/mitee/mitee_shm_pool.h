/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_SHM_POOL_H
#define _MITEE_SHM_POOL_H

#include <linux/tee_core.h>

/* Map the stock 2-MiB static part of a larger IPC backing; no ownership grant. */
struct tee_shm_pool *mitee_shm_pool_create(u64 pa, u64 backing_size,
					   void **mapping);
/* Once before publication; callbacks must outlive all pool users. */
void mitee_shm_pool_set_tracker(struct tee_shm_pool *pool,
				int (*track)(void *, struct tee_shm *),
			       void (*untrack)(void *, struct tee_shm *), void *data);
#endif
