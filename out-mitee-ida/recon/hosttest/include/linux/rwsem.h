#ifndef _FAKE_RWSEM_H
#define _FAKE_RWSEM_H
struct rw_semaphore { int dummy; };
#define DECLARE_RWSEM(name) struct rw_semaphore name = { 0 }
static inline void down_read(struct rw_semaphore *s) { (void)s; }
static inline void down_write(struct rw_semaphore *s) { (void)s; }
static inline void up_read(struct rw_semaphore *s) { (void)s; }
static inline void up_write(struct rw_semaphore *s) { (void)s; }
#endif
