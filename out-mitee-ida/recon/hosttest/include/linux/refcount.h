#ifndef _FAKE_REFCOUNT_H
#define _FAKE_REFCOUNT_H
#include <stdbool.h>
typedef struct { int refs; } refcount_t;
static inline void refcount_set(refcount_t *r, int v) { r->refs = v; }
static inline void refcount_inc(refcount_t *r) { r->refs++; }
static inline bool refcount_inc_not_zero(refcount_t *r) { if (r->refs <= 0) return false; r->refs++; return true; }
static inline bool refcount_dec_and_test(refcount_t *r) { return --r->refs == 0; }
#endif
