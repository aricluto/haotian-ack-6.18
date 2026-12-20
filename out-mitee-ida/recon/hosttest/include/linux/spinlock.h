#ifndef _FAKE_SPINLOCK_H
#define _FAKE_SPINLOCK_H
typedef int spinlock_t;
typedef unsigned long flags_t;
static inline void spin_lock_init(spinlock_t *l) { (void)l; }
#define spin_lock_irqsave(l, f) do { (void)(l); (f) = 0; } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(l); (void)(f); } while (0)
#endif
