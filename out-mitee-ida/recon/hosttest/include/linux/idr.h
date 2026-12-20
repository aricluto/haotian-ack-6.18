#ifndef _FAKE_IDR_H
#define _FAKE_IDR_H
#include <stdbool.h>
#include <string.h>
#include <linux/errno.h>

#define FAKE_IDR_MAX 64

struct fake_idr_slot {
	int id;
	void *ptr;
};

struct idr {
	struct fake_idr_slot slots[FAKE_IDR_MAX];
};

static inline void idr_init(struct idr *i)
{
	memset(i, 0, sizeof(*i));
}

static inline void idr_destroy(struct idr *i)
{
	memset(i, 0, sizeof(*i));
}

static inline int idr_alloc(struct idr *i, void *ptr, int start, int end,
			    int gfp)
{
	int id, s;

	(void)gfp;
	if (start < 1)
		start = 1;
	if (end <= 0 || end > (1 << 30))
		end = 1 << 30;
	for (id = start; id < end; id++) {
		bool used = false;

		for (s = 0; s < FAKE_IDR_MAX; s++) {
			if (i->slots[s].ptr && i->slots[s].id == id) {
				used = true;
				break;
			}
		}
		if (used)
			continue;
		for (s = 0; s < FAKE_IDR_MAX; s++) {
			if (!i->slots[s].ptr) {
				i->slots[s].id = id;
				i->slots[s].ptr = ptr;
				return id;
			}
		}
		return -ENOSPC;
	}
	return -ENOSPC;
}

static inline void *idr_find(const struct idr *i, int id)
{
	int s;

	for (s = 0; s < FAKE_IDR_MAX; s++) {
		if (i->slots[s].ptr && i->slots[s].id == id)
			return i->slots[s].ptr;
	}
	return NULL;
}

static inline void *idr_remove(struct idr *i, int id)
{
	int s;

	for (s = 0; s < FAKE_IDR_MAX; s++) {
		if (i->slots[s].ptr && i->slots[s].id == id) {
			void *ptr = i->slots[s].ptr;

			i->slots[s].ptr = NULL;
			i->slots[s].id = 0;
			return ptr;
		}
	}
	return NULL;
}

static inline void *idr_get_next(struct idr *i, int *id)
{
	int s, best = 0;
	void *ptr = NULL;

	for (s = 0; s < FAKE_IDR_MAX; s++) {
		if (!i->slots[s].ptr || i->slots[s].id < *id)
			continue;
		if (!ptr || i->slots[s].id < best) {
			best = i->slots[s].id;
			ptr = i->slots[s].ptr;
		}
	}
	if (ptr)
		*id = best;
	return ptr;
}
#endif
