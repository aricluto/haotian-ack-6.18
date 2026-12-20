// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/string.h>
#include "mitee_msgq_owner.h"

extern void *gh_msgq_register(int label);
extern int gh_msgq_unregister(void *msgq);
extern int gh_msgq_cancel(void *msgq);
extern int gh_msgq_send(void *msgq, const void *buf, size_t len, unsigned long flags);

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

int mitee_msgq_owner_open(struct mitee_msgq_owner *owner,
			  const struct mitee_msgq_platform_config *cfg)
{
	union mitee_call_args args = {};
	void *msgq_desc;
	unsigned long flags;
	int ret;

	if (!owner || !cfg || !owner->initialized)
		return -EINVAL;
	if (cfg->peer_name < GH_TRUSTED_VM || cfg->peer_name > GH_OEM_VM)
		return -EINVAL;
	if (!cfg->base || (cfg->base & 0xfff) || cfg->size < 0x200000 ||
	    (cfg->size & 0xfff) || cfg->base + cfg->size - 1 < cfg->base)
		return -EINVAL;
	mutex_lock(&owner->lifecycle_lock);
	if (owner->queue_owned || owner->msgq_desc || owner->transport_ready) {
		ret = -EBUSY;
		goto out_unlock;
	}
	ret = mitee_msg_queue_init(&owner->queue);
	if (ret)
		goto out_unlock;
	owner->queue_owned = true;
	msgq_desc = gh_msgq_register(5);
	if (IS_ERR_OR_NULL(msgq_desc)) {
		owner->msgq_desc = NULL;
		ret = msgq_desc ? PTR_ERR(msgq_desc) : -ENODEV;
		mitee_msgq_owner_close_locked(owner);
		goto out_unlock;
	}
	owner->msgq_desc = msgq_desc;
	ret = mitee_msgq_transport_init(&owner->transport, msgq_desc,
					cfg->base, cfg->size);
	if (ret)
		goto fail_close;
	owner->transport_ready = true;
	ret = mitee_msgq_control_init(&owner->control, &owner->transport,
				      cfg->peer_name, cfg->label);
	if (ret)
		goto fail_close;
	owner->control_ready = true;
	args.keys[0] = 12;
	args.keys[1] = owner->queue.pa;
	args.keys[2] = owner->queue.queue_size;
	ret = mitee_msgq_round_trip_call(&owner->transport, &args);
	if (ret)
		goto fail_close;
	ret = mitee_msgq_receiver_start(&owner->receiver, &owner->control);
	if (ret)
		goto fail_close;
	ret = mitee_msgq_notifier_start(&owner->notifier, &owner->control);
	if (ret)
		goto fail_close;
	if (READ_ONCE(owner->transport.closed)) {
		ret = -ESHUTDOWN;
		goto fail_close;
	}
	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->accepting = true;
	spin_unlock_irqrestore(&owner->admission_lock, flags);
	mutex_unlock(&owner->lifecycle_lock);
	return 0;

fail_close:
	mitee_msgq_owner_close_locked(owner);
out_unlock:
	mutex_unlock(&owner->lifecycle_lock);
	return ret;
}

int mitee_msgq_owner_close_locked(struct mitee_msgq_owner *owner)
{
	struct wait_queue_entry wait;
	unsigned long flags;
	int ret = 0, err;

	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->accepting = false;
	spin_unlock_irqrestore(&owner->admission_lock, flags);

	if (owner->control_ready)
		mitee_msgq_control_stop(&owner->control, -ESHUTDOWN);
	else if (owner->msgq_desc)
		gh_msgq_cancel(owner->msgq_desc);

	if (owner->notifier.registered)
		ret = mitee_msgq_notifier_stop(&owner->notifier);
	if (owner->receiver.task) {
		err = mitee_msgq_receiver_stop(&owner->receiver);
		if (err)
			pr_warn("mitee: receiver stop returned %d\n", err);
	}

	if (READ_ONCE(owner->active_callers)) {
		init_wait_entry(&wait, 0);
		for (;;) {
			prepare_to_wait_event(&owner->callers_wait, &wait,
					      TASK_UNINTERRUPTIBLE);
			if (!READ_ONCE(owner->active_callers))
				break;
			schedule();
		}
		finish_wait(&owner->callers_wait, &wait);
	}
	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->accepting = false;
	spin_unlock_irqrestore(&owner->admission_lock, flags);

	if (!ret) {
		if (owner->control_ready) {
			err = mitee_msgq_control_reclaim(&owner->control);
			if (err) {
				ret = err;
				goto done;
			}
		}
		if (owner->msgq_desc) {
			err = gh_msgq_unregister(owner->msgq_desc);
			if (err) {
				ret = err;
				goto done;
			}
			owner->msgq_desc = NULL;
		}
		if (owner->queue_owned) {
			mitee_msg_queue_deinit(&owner->queue);
			owner->queue_owned = false;
		}
		owner->control_ready = false;
		owner->transport_ready = false;
		memset(&owner->receiver, 0, sizeof(owner->receiver));
		memset(&owner->notifier, 0, sizeof(owner->notifier));
		ret = 0;
	}
done:
	owner->cleanup_error = ret;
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

int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args)
{
	unsigned long flags;
	int ret;

	if (!owner || !args || !owner->initialized)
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
	wake_up(&owner->callers_wait);
	spin_unlock_irqrestore(&owner->admission_lock, flags);
	return ret;
}

int mitee_msgq_round_trip_call(struct mitee_msgq_transport *transport,
			       union mitee_call_args *args)
{
	u8 frame[80] __aligned(8) = { 0 };
	u64 cmd;
	bool fast_lock;
	int ret;

	if (!transport || !args)
		return -EINVAL;
	cmd = args->keys[0];
	fast_lock = !(((s32)cmd <= -1) ||
		      ((u64)(cmd - 13) >= 0xfffffffffffffffdULL));
	if (fast_lock)
		mutex_lock(&transport->fast_lock);
	mutex_lock(&transport->lock);
	if (transport->closed) {
		ret = -ESHUTDOWN;
		goto out_unlock;
	}
	if (cmd == 12) {
		if (transport->queue_frozen) {
			ret = -EBUSY;
		} else {
			transport->queue_pa = args->keys[1];
			transport->queue_size = args->keys[2];
			ret = 0;
		}
		goto out_unlock;
	}
	if (cmd == 11) {
		args->keys[0] = transport->static_pa + 0x200000;
		args->keys[1] = transport->static_size - 0x200000;
		ret = 0;
		goto out_unlock;
	}
	if (cmd == 10) {
		args->keys[0] = transport->static_pa;
		args->keys[1] = 0x200000;
		args->keys[2] = 1;
		ret = 0;
		goto out_unlock;
	}
	if (transport->vm_state < 2) {
		ret = -EAGAIN;
		goto out_unlock;
	}
	ret = mitee_msgq_pack_call(frame, sizeof(frame), args);
	if (ret)
		goto out_unlock;
	ret = gh_msgq_send(transport->msgq_desc, frame, sizeof(frame), 0);
	if (ret) {
		mitee_msgq_transport_stop_locked(transport, ret);
		goto out_unlock;
	}
	mutex_unlock(&transport->lock);
	{
		enum mitee_msgq_type reply_type =
			((s32)cmd <= -1) ? MITEE_MSGQ_REPLY : MITEE_MSGQ_FASTCALL_REPLY;
		ret = mitee_msgq_replies_wait(&transport->replies, reply_type, args);
	}
	if (fast_lock)
		mutex_unlock(&transport->fast_lock);
	return ret;

out_unlock:
	mutex_unlock(&transport->lock);
	if (fast_lock)
		mutex_unlock(&transport->fast_lock);
	return ret;
}

int mitee_msgq_owner_quiesce(struct mitee_msgq_owner *owner)
{
	struct wait_queue_entry wait;
	unsigned long flags;

	if (!owner || !owner->initialized)
		return -EINVAL;
	mutex_lock(&owner->lifecycle_lock);
	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->accepting = false;
	spin_unlock_irqrestore(&owner->admission_lock, flags);
	if (owner->control_ready)
		mitee_msgq_control_stop(&owner->control, -ESHUTDOWN);
	else if (owner->msgq_desc)
		gh_msgq_cancel(owner->msgq_desc);
	if (READ_ONCE(owner->active_callers)) {
		init_wait_entry(&wait, 0);
		for (;;) {
			prepare_to_wait_event(&owner->callers_wait, &wait,
					      TASK_UNINTERRUPTIBLE);
			if (!READ_ONCE(owner->active_callers))
				break;
			schedule();
		}
		finish_wait(&owner->callers_wait, &wait);
	}
	spin_lock_irqsave(&owner->admission_lock, flags);
	owner->accepting = false;
	spin_unlock_irqrestore(&owner->admission_lock, flags);
	mutex_unlock(&owner->lifecycle_lock);
	return 0;
}

