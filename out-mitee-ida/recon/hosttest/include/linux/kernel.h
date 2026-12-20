#ifndef _FAKE_KERNEL_H
#define _FAKE_KERNEL_H
#include <stddef.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <stdlib.h>
#ifndef container_of
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#ifndef BUG_ON
#define BUG_ON(c) do { if (c) abort(); } while (0)
#endif
#endif
