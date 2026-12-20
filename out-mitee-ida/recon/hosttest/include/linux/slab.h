#ifndef _FAKE_SLAB_H
#define _FAKE_SLAB_H
#include <stdlib.h>
#include <string.h>
#define GFP_KERNEL 0
#ifndef __GFP_ZERO
#define __GFP_ZERO 0x100
#endif

int hosttest_alloc_fail(void) __attribute__((weak));

static inline void *kzalloc(size_t s, int g)
{
	(void)g;
	if (hosttest_alloc_fail && hosttest_alloc_fail())
		return NULL;
	return calloc(1, s);
}

static inline void *kmalloc(size_t s, int g)
{
	(void)g;
	if (hosttest_alloc_fail && hosttest_alloc_fail())
		return NULL;
	return malloc(s);
}

static inline void *kmemdup(const void *src, size_t len, int g)
{
	void *p;

	(void)g;
	if (hosttest_alloc_fail && hosttest_alloc_fail())
		return NULL;
	p = malloc(len);
	if (p)
		memcpy(p, src, len);
	return p;
}

static inline void kfree(void *p) { free(p); }
#endif
