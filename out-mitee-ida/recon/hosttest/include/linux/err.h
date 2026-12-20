#ifndef _FAKE_ERR_H
#define _FAKE_ERR_H
#include <stdint.h>
#include <stdbool.h>
#define ERR_PTR(e) ((void *)(long)(e))
static inline bool IS_ERR(const void *p) { return (long)p < 0 && (long)p > -4096; }
static inline long PTR_ERR(const void *p) { return (long)p; }
static inline bool IS_ERR_OR_NULL(const void *p) { return !p || IS_ERR(p); }
#endif
