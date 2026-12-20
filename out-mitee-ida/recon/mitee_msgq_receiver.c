// SPDX-License-Identifier: GPL-2.0-only
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include "mitee_msgq_receiver.h"

#define GH_RM_NOTIF_VM_STATUS 0x56100008ul

extern int gh_msgq_recv(void *msgq, void *buf, size_t len, size_t *recv_len,
			unsigned long flags);
extern int gh_rm_register_notifier(struct notifier_block *nb);
extern int gh_rm_unregister_notifier(struct notifier_block *nb);

static int mitee_msgq_receiver_thread(void *arg);

int mitee_msgq_receiver_dispatch(struct mitee_msgq_control *control,
				 const void *buf, size_t len)
{
	const u8 *p = buf;

	if (!control || !buf || len < 40 || len > 240)
		return -EINVAL;
	if (get_unaligned_le32(p + 8))
		return mitee_msgq_transport_receive(control->asoc, buf, len);
	return mitee_msgq_control_receive(control, buf, len);
}

int mitee_msgq_receiver_start(struct mitee_msgq_receiver *receiver,
			      struct mitee_msgq_control *control)
{
	struct task_struct *task;

	if (!receiver || !control)
		return -EINVAL;
	if (!control->asoc)
		return -EINVAL;
	if (receiver->task)
		return -EBUSY;
	if (READ_ONCE(control->asoc->closed))
		return -ESHUTDOWN;
	receiver->control = control;
	WRITE_ONCE(receiver->stop_requested, false);
	receiver->last_error = 0;
	init_waitqueue_head(&receiver->retry_wait);
	task = kthread_create_on_node(mitee_msgq_receiver_thread, receiver,
				      NUMA_NO_NODE, "mitee_msgq_recv");
	if (IS_ERR(task))
		return PTR_ERR(task);
	get_task_struct(task);
	receiver->task = task;
	wake_up_process(task);
	return 0;
}

int mitee_msgq_receiver_stop(struct mitee_msgq_receiver *receiver)
{
	struct task_struct *task;
	int ret;

	if (!receiver || !receiver->control)
		return -EINVAL;
	WRITE_ONCE(receiver->stop_requested, true);
	wake_up(&receiver->retry_wait);
	mitee_msgq_control_stop(receiver->control, -ESHUTDOWN);
	task = receiver->task;
	if (!task)
		return 0;
	ret = kthread_stop_put(task);
	receiver->task = NULL;
	if (ret == -ESHUTDOWN)
		return 0;
	return ret;
}

static int mitee_receiver_retryable(int ret)
{
	switch (ret) {
	case 0:
	case -EINVAL:
	case -EAGAIN:
	case -EPROTO:
	case -EMSGSIZE:
	case -EOPNOTSUPP:
		return 1;
	default:
		return 0;
	}
}

static int mitee_msgq_receiver_thread(void *arg)
{
	struct mitee_msgq_receiver *receiver = arg;
	struct mitee_msgq_control *control = receiver->control;
	struct mitee_msgq_transport *transport = control->asoc;
	u8 buf[240];
	size_t recv_len;
	struct wait_queue_entry wait;
	unsigned long timeout;
	int ret = -ESHUTDOWN;

	memset(buf, 0, sizeof(buf));
	if (kthread_should_stop())
		goto shutdown;
	for (;;) {
		if (kthread_should_stop())
			goto shutdown;
		if (READ_ONCE(receiver->stop_requested) || READ_ONCE(transport->closed))
			goto shutdown;
		recv_len = 0;
		ret = gh_msgq_recv(transport->msgq_desc, buf, sizeof(buf),
				   &recv_len, 0);
		if (READ_ONCE(receiver->stop_requested) || READ_ONCE(transport->closed))
			goto shutdown;
		if (!ret) {
			ret = mitee_msgq_receiver_dispatch(control, buf, recv_len);
			if (READ_ONCE(transport->closed))
				goto finish;
			if (mitee_receiver_retryable(ret))
				continue;
			goto finish;
		}
		if (ret != -EAGAIN)
			goto finish;
		if (READ_ONCE(receiver->stop_requested) || READ_ONCE(transport->closed))
			goto shutdown;
		if (kthread_should_stop())
			goto shutdown;
		init_wait_entry(&wait, 0);
		prepare_to_wait_event(&receiver->retry_wait, &wait,
				      TASK_UNINTERRUPTIBLE);
		if (!READ_ONCE(receiver->stop_requested)) {
			timeout = 5;
			do {
				if (READ_ONCE(transport->closed) || kthread_should_stop())
					break;
				if (!timeout)
					break;
				timeout = schedule_timeout(timeout);
				prepare_to_wait_event(&receiver->retry_wait, &wait,
						      TASK_UNINTERRUPTIBLE);
			} while (!READ_ONCE(receiver->stop_requested));
		}
		finish_wait(&receiver->retry_wait, &wait);
	}
shutdown:
	ret = -ESHUTDOWN;
finish:
	if (ret == -EAGAIN || ret == 0)
		ret = -ESHUTDOWN;
	receiver->last_error = ret;
	mitee_msgq_control_stop(control, ret);
	return ret;
}

int mitee_msgq_rm_notify(struct notifier_block *nb, unsigned long action, void *data)
{
	struct mitee_msgq_notifier *notifier = container_of(nb, struct mitee_msgq_notifier, block);
	const struct gh_rm_notif_vm_status_payload *payload = data;
	int ret;

	if (action != GH_RM_NOTIF_VM_STATUS || !payload)
		return 0;
	if (payload->vm_status != 11 && payload->vm_status != 2)
		return 0;
	ret = mitee_msgq_control_vm_status(notifier->control, payload->vmid,
					   payload->vm_status);
	if (ret)
		notifier->last_error = ret;
	return 1;
}

int mitee_msgq_notifier_start(struct mitee_msgq_notifier *notifier,
			      struct mitee_msgq_control *control)
{
	int ret;

	if (!notifier || !control)
		return -EINVAL;
	if (!control->asoc)
		return -EINVAL;
	if (notifier->registered)
		return -EBUSY;
	if (control->asoc->closed)
		return -ESHUTDOWN;
	notifier->block.notifier_call = mitee_msgq_rm_notify;
	notifier->control = control;
	notifier->block.priority = 0x7fffffff;
	notifier->last_error = 0;
	ret = gh_rm_register_notifier(&notifier->block);
	if (ret)
		notifier->last_error = ret;
	else
		notifier->registered = true;
	return ret;
}

int mitee_msgq_notifier_stop(struct mitee_msgq_notifier *notifier)
{
	int ret;

	if (!notifier || !notifier->control)
		return -EINVAL;
	mitee_msgq_control_stop(notifier->control, -ESHUTDOWN);
	if (!notifier->registered)
		return 0;
	ret = gh_rm_unregister_notifier(&notifier->block);
	if (ret)
		notifier->last_error = ret;
	else
		notifier->registered = false;
	return ret;
}

