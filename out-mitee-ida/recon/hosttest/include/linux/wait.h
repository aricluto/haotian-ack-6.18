#ifndef _FAKE_WAIT_H
#define _FAKE_WAIT_H
struct wait_queue_head { int dummy; };
typedef struct wait_queue_head wait_queue_head_t;
struct wait_queue_entry { int dummy; };
#define TASK_INTERRUPTIBLE 1
#define TASK_UNINTERRUPTIBLE 2
void hosttest_wait_schedule(void) __attribute__((weak));
int hosttest_prepare_to_wait_result(void) __attribute__((weak));
static inline void init_waitqueue_head(wait_queue_head_t *w) { (void)w; }
static inline void wake_up(wait_queue_head_t *w) { (void)w; }
static inline void wake_up_all(wait_queue_head_t *w) { (void)w; }
static inline void init_wait_entry(struct wait_queue_entry *w, int f) { (void)w; (void)f; }
static inline int prepare_to_wait_event(wait_queue_head_t *q, struct wait_queue_entry *w, int s)
{
	(void)q;
	(void)w;
	(void)s;
	if (hosttest_prepare_to_wait_result)
		return hosttest_prepare_to_wait_result();
	return 0;
}
static inline void finish_wait(wait_queue_head_t *q, struct wait_queue_entry *w) { (void)q; (void)w; }
#define wait_event_interruptible(wq_head, condition)			\
({									\
	__label__ __out;						\
	int __ret = 0;							\
	if (!(condition)) {						\
		struct wait_queue_entry __wq_entry;			\
		init_wait_entry(&__wq_entry, 0);			\
		for (;;) {						\
			int __int = prepare_to_wait_event(&(wq_head),	\
					&__wq_entry, TASK_INTERRUPTIBLE); \
			if (condition)					\
				break;					\
			if (__int) {					\
				__ret = __int;				\
				goto __out;				\
			}						\
			if (hosttest_wait_schedule)			\
				hosttest_wait_schedule();		\
		}							\
		finish_wait(&(wq_head), &__wq_entry);			\
	}								\
__out:	__ret;								\
})
#endif
