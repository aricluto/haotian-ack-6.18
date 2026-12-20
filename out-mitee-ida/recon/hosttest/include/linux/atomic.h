#ifndef _FAKE_ATOMIC_H
#define _FAKE_ATOMIC_H
typedef struct { unsigned long long v; } atomic64_t;
static inline unsigned long long atomic64_read(const atomic64_t *a) { return a->v; }
static inline void atomic64_set(atomic64_t *a, unsigned long long v) { a->v = v; }
#define smp_load_acquire(p) (*(p))
#define smp_store_release(p, v) do { *(p) = (v); } while (0)
#endif
