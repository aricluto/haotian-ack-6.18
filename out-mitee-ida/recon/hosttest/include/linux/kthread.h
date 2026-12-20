#ifndef _FAKE_KTHREAD_H
#define _FAKE_KTHREAD_H
#include <linux/types.h>

struct mm_struct;
struct task_struct {
	int dummy;
	struct mm_struct *mm;
	int (*host_threadfn)(void *);
	void *host_data;
	void *host_affinity;
	int host_index;
	int host_node;
	int host_wakes;
	int host_stopped;
};

#define NUMA_NO_NODE (-1)

struct task_struct *kthread_create_on_node(int (*threadfn)(void *data),
					   void *data, int node,
					   const char namefmt[], ...);
void kthread_bind_mask(struct task_struct *k, const void *mask);
int wake_up_process(struct task_struct *k);
bool kthread_should_stop(void);
int kthread_stop_put(struct task_struct *k);
#endif
