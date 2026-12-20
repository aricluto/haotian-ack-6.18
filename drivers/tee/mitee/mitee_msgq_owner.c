// SPDX-License-Identifier: GPL-2.0-only
/* Explicit owner for recovered stock probe/receive/RM paths; no TEE device yet. */
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/gunyah/gh_msgq.h>
#include <linux/mm.h>
#include <linux/overflow.h>
#include <linux/string.h>
#include "mitee_msgq_owner.h"

int mitee_msgq_owner_init(struct mitee_msgq_owner *owner)
{
	if (!owner)
		return -EINVAL;
	memset(owner, 0, sizeof(*owner));
	mutex_init(&owner->lifecycle_lock);
	spin_lock_init(&owner->admission_lock);
	init_waitqueue_head(&owner->callers_wait);
	owner->initialized = true;
	return 0;
}

static void mitee_msgq_owner_accept(struct mitee_msgq_owner *owner, bool accepting)
{
	unsigned long flags;

	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->accepting = accepting;
	spin_unlock_irqrestore(&owner->admission_lock, flags);
}

static int mitee_msgq_owner_close_locked(struct mitee_msgq_owner *owner)
{
	int ret, notifier_error = 0;

	mitee_msgq_owner_accept(owner, false);
	if (owner->control_ready)
		mitee_msgq_control_stop(&owner->control, -ESHUTDOWN);
	else if (owner->msgq_desc)
		gh_msgq_cancel(owner->msgq_desc);
	if (owner->notifier.registered)
		notifier_error = mitee_msgq_notifier_stop(&owner->notifier);
	if (owner->receiver.task)
		/* An exited worker's error does not prevent joining/releasing its task. */
		mitee_msgq_receiver_stop(&owner->receiver);
	wait_event(owner->callers_wait, !READ_ONCE(owner->active_callers));
	/* Pair with the final caller's decrement + wake while holding admission_lock. */
	mitee_msgq_owner_accept(owner, false);
	if (notifier_error) {
		ret = notifier_error;
		goto retain;
	}
	if (owner->control_ready) {
		ret = mitee_msgq_control_reclaim(&owner->control);
		if (ret)
			goto retain;
	}
	if (owner->msgq_desc) {
		ret = gh_msgq_unregister(owner->msgq_desc);
		if (ret)
			goto retain;
		owner->msgq_desc = NULL;
	}
	if (owner->queue_owned) {
		mitee_msg_queue_deinit(&owner->queue);
		owner->queue_owned = false;
	}
	if (owner->control_ready) {
		mutex_destroy(&owner->control.lock);
		owner->control_ready = false;
	}
	if (owner->transport_ready) {
		mutex_destroy(&owner->transport.fast_lock);
		mutex_destroy(&owner->transport.send_lock);
		owner->transport_ready = false;
	}
	memset(&owner->receiver, 0, sizeof(owner->receiver));
	memset(&owner->notifier, 0, sizeof(owner->notifier));
	owner->cleanup_error = 0;
	return 0;
retain:
	owner->cleanup_error = ret;
	return ret;
}

int mitee_msgq_owner_open(struct mitee_msgq_owner *owner,
			  const struct mitee_msgq_platform_config *config)
{
	union mitee_call_args args = { .words = { MITEE_CMD_REGISTER_QUEUE } };
	u64 end;
	int ret;

	if (!owner || !owner->initialized || !config ||
	    config->peer <= GH_PRIMARY_VM || config->peer >= GH_VM_MAX ||
	    !config->pa || !IS_ALIGNED(config->pa, PAGE_SIZE) ||
	    !IS_ALIGNED(config->size, PAGE_SIZE) ||
	    config->size < MITEE_MSGQ_STATIC_SIZE ||
	    check_add_overflow(config->pa, config->size - 1, &end))
		return -EINVAL;
	mutex_lock(&owner->lifecycle_lock);
	if (owner->queue_owned || owner->msgq_desc || owner->transport_ready) {
		ret = -EBUSY;
		goto out;
	}
	ret = mitee_msg_queue_init(&owner->queue);
	if (ret)
		goto out;
	owner->queue_owned = true;
	owner->msgq_desc = gh_msgq_register(MITEE_MSGQ_CHANNEL_LABEL);
	if (IS_ERR_OR_NULL(owner->msgq_desc)) {
		ret = owner->msgq_desc ? PTR_ERR(owner->msgq_desc) : -ENODEV;
		owner->msgq_desc = NULL;
		goto unwind;
	}
	ret = mitee_msgq_transport_init(&owner->transport, owner->msgq_desc,
					config->pa, config->size);
	if (ret)
		goto unwind;
	owner->transport_ready = true;
	ret = mitee_msgq_control_init(&owner->control, &owner->transport,
				      config->peer, config->label);
	if (ret)
		goto unwind;
	owner->control_ready = true;
	args.words[1] = owner->queue.pa;
	args.words[2] = owner->queue.queue_size;
	ret = mitee_msgq_round_trip_call(&owner->transport, &args);
	if (ret)
		goto unwind;
	ret = mitee_msgq_receiver_start(&owner->receiver, &owner->control);
	if (ret)
		goto unwind;
	/* Queue, descriptor, control and receiver exist before RM publication. */
	ret = mitee_msgq_notifier_start(&owner->notifier, &owner->control);
	if (ret)
		goto unwind;
	if (READ_ONCE(owner->transport.closed)) {
		ret = -ESHUTDOWN;
		goto unwind;
	}
	mitee_msgq_owner_accept(owner, true);
	goto out;
unwind:
	/* Preserve startup error; cleanup_error records any retained-resource failure. */
	mitee_msgq_owner_close_locked(owner);
out:
	mutex_unlock(&owner->lifecycle_lock);
	return ret;
}

int mitee_msgq_owner_call(struct mitee_msgq_owner *owner, union mitee_call_args *args)
{
	unsigned long flags;
	int ret;

	if (!owner || !owner->initialized || !args)
		return -EINVAL;
	spin_lock_irqsave(&owner->admission_lock, flags);
	if (!owner->accepting) {
		spin_unlock_irqrestore(&owner->admission_lock, flags);
		return -ESHUTDOWN;
	}
	owner->active_callers++;
	spin_unlock_irqrestore(&owner->admission_lock, flags);
	ret = mitee_msgq_round_trip_call(&owner->transport, args);
	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->active_callers--;
	wake_up_all(&owner->callers_wait);
	spin_unlock_irqrestore(&owner->admission_lock, flags);
	return ret;
}

int mitee_msgq_owner_close(struct mitee_msgq_owner *owner)
{
	int ret;

	if (!owner || !owner->initialized)
		return -EINVAL;
	mutex_lock(&owner->lifecycle_lock);
	ret = mitee_msgq_owner_close_locked(owner);
	mutex_unlock(&owner->lifecycle_lock);
	return ret;
}

int mitee_msgq_owner_quiesce(struct mitee_msgq_owner *owner)
{
	if (!owner || !owner->initialized)
		return -EINVAL;
	mutex_lock(&owner->lifecycle_lock);
	mitee_msgq_owner_accept(owner, false);
	if (owner->control_ready)
		mitee_msgq_control_stop(&owner->control, -ESHUTDOWN);
	else if (owner->msgq_desc)
		gh_msgq_cancel(owner->msgq_desc);
	wait_event(owner->callers_wait, !READ_ONCE(owner->active_callers));
	mitee_msgq_owner_accept(owner, false);
	mutex_unlock(&owner->lifecycle_lock);
	return 0;
}
