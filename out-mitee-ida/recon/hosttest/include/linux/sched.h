#ifndef _FAKE_SCHED_H
#define _FAKE_SCHED_H
#include <linux/wait.h>
#include <linux/kthread.h>

extern struct task_struct hosttest_current;
#define current (&hosttest_current)

void hosttest_schedule_hook(void) __attribute__((weak));

static inline long schedule_timeout(long t) { (void)t; return 0; }
static inline void schedule(void)
{
	if (hosttest_schedule_hook)
		hosttest_schedule_hook();
}
#endif
