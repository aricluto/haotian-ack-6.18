#ifndef _FAKE_RCUPDATE_H
#define _FAKE_RCUPDATE_H
static inline void rcu_read_lock(void) {}
static inline void rcu_read_unlock(void) {}
#endif
