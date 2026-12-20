#ifndef _FAKE_SCHED_H
#define _FAKE_SCHED_H
#include <linux/kthread.h>
#include <linux/types.h>
#include <linux/wait.h>

void hosttest_schedule_hook(void) __attribute__((weak));

static inline struct task_struct *hosttest_get_current(void)
{
	static struct task_struct host_current;

	return &host_current;
}
#define current hosttest_get_current()

static inline long schedule_timeout(long t) { (void)t; return 0; }
static inline void schedule(void)
{
	if (hosttest_schedule_hook)
		hosttest_schedule_hook();
}
#endif
