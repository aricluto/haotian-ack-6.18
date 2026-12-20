// SPDX-License-Identifier: GPL-2.0-only
/* Stock receive thread .text 0x6458, with explicit cancellation and task lifetime. */
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/gunyah/gh_msgq.h>
#include <linux/jiffies.h>
#include <linux/sched/task.h>
#include <linux/unaligned.h>
#include "mitee_msgq_receiver.h"

int mitee_msgq_receiver_dispatch(struct mitee_msgq_control *control,
				const void *buffer, size_t size)
{
	const u8 *bytes = buffer;

	if (!control || !buffer || size < MITEE_MSGQ_HEADER_SIZE ||
	    size > MITEE_MSGQ_MAX_SIZE)
		return -EINVAL;
	if (get_unaligned_le32(bytes + 8) == MITEE_MSGQ_CONTROL)
		return mitee_msgq_control_receive(control, buffer, size);
	return mitee_msgq_transport_receive(control->transport, buffer, size);
}

static int mitee_msgq_receiver_thread(void *data)
{
	struct mitee_msgq_receiver *receiver = data;
	struct mitee_msgq_control *control = receiver->control;
	struct mitee_msgq_transport *transport = control->transport;
	u8 buffer[MITEE_MSGQ_MAX_SIZE];
	size_t size;
	int ret = -ESHUTDOWN;

	while (!kthread_should_stop() && !READ_ONCE(receiver->stop_requested) &&
	       !READ_ONCE(transport->closed)) {
		size = 0;
		ret = gh_msgq_recv(transport->msgq_desc, buffer, sizeof(buffer), &size, 0);
		if (READ_ONCE(receiver->stop_requested) || READ_ONCE(transport->closed)) {
			ret = -ESHUTDOWN;
			break;
		}
		if (ret == -EAGAIN) {
			wait_event_timeout(receiver->retry_wait,
				READ_ONCE(receiver->stop_requested) ||
				READ_ONCE(transport->closed) || kthread_should_stop(),
				msecs_to_jiffies(20));
			ret = -ESHUTDOWN;
			continue;
		}
		if (ret)
			break;
		ret = mitee_msgq_receiver_dispatch(control, buffer, size);
		if (READ_ONCE(transport->closed))
			break;
		/* Stock drops malformed/unknown packets; overflow is fatal here. */
		if (!ret || ret == -EINVAL || ret == -EPROTO || ret == -EMSGSIZE ||
		    ret == -EOPNOTSUPP || ret == -EAGAIN) {
			ret = -ESHUTDOWN;
			continue;
		}
		break;
	}
	if (!ret || ret == -EAGAIN)
		ret = -ESHUTDOWN;
	WRITE_ONCE(receiver->last_error, ret);
	mitee_msgq_control_stop(control, ret);
	return ret;
}

int mitee_msgq_receiver_start(struct mitee_msgq_receiver *receiver,
			     struct mitee_msgq_control *control)
{
	struct task_struct *task;

	if (!receiver || !control || !control->transport)
		return -EINVAL;
	if (receiver->task)
		return -EBUSY;
	if (READ_ONCE(control->transport->closed))
		return -ESHUTDOWN;
	receiver->control = control;
	WRITE_ONCE(receiver->stop_requested, false);
	WRITE_ONCE(receiver->last_error, 0);
	init_waitqueue_head(&receiver->retry_wait);
	task = kthread_create(mitee_msgq_receiver_thread, receiver, "mitee_msgq_recv");
	if (IS_ERR(task))
		return PTR_ERR(task);
	/* Hold a reference even if the worker exits before the owner stops it. */
	get_task_struct(task);
	receiver->task = task;
	wake_up_process(task);
	return 0;
}

int mitee_msgq_receiver_stop(struct mitee_msgq_receiver *receiver)
{
	int ret;

	if (!receiver || !receiver->control)
		return -EINVAL;
	WRITE_ONCE(receiver->stop_requested, true);
	wake_up_all(&receiver->retry_wait);
	mitee_msgq_control_stop(receiver->control, -ESHUTDOWN);
	if (!receiver->task)
		return 0;
	ret = kthread_stop_put(receiver->task);
	receiver->task = NULL;
	return ret == -ESHUTDOWN ? 0 : ret;
}
