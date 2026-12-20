#ifndef _FAKE_WQ_H
#define _FAKE_WQ_H
#include <stdlib.h>
#define WQ_MEM_RECLAIM (1<<3)
#define WQ_UNBOUND (1<<1)
struct work_struct { void (*func)(struct work_struct *); };
struct workqueue_struct { int dummy; };
#define INIT_WORK(w, f) do { (w)->func = (f); } while (0)
static inline bool queue_work(struct workqueue_struct *w, struct work_struct *work) { (void)w; (void)work; return true; }
static inline struct workqueue_struct *alloc_workqueue(const char *n, unsigned int f, int m) { (void)n; (void)f; (void)m; return calloc(1, sizeof(struct workqueue_struct)); }
static inline void flush_workqueue(struct workqueue_struct *w) { (void)w; }
static inline void destroy_workqueue(struct workqueue_struct *w) { free(w); }
#endif
