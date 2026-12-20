#ifndef _FAKE_SCHED_TASK_H
#define _FAKE_SCHED_TASK_H

struct task_struct;

static inline struct task_struct *get_task_struct(struct task_struct *t)
{
	return t;
}

#endif
