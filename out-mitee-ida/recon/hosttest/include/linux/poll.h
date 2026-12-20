#ifndef _FAKE_POLL_H
#define _FAKE_POLL_H
#include <linux/types.h>
#include <linux/fs.h>
#include <linux/wait.h>

#define EPOLLIN		0x00000001U
#define EPOLLERR	0x00000008U
#define EPOLLHUP	0x00000010U
#define EPOLLRDNORM	0x00000040U

typedef void (*poll_queue_proc)(struct file *, wait_queue_head_t *,
				struct poll_table_struct *);

struct poll_table_struct {
	poll_queue_proc _qproc;
	__poll_t _key;
};
typedef struct poll_table_struct poll_table;

static inline void poll_wait(struct file *file, wait_queue_head_t *wq,
			     poll_table *p)
{
	if (p && p->_qproc)
		p->_qproc(file, wq, p);
}
#endif
