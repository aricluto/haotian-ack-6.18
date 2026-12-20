// SPDX-License-Identifier: GPL-2.0-only
/* Stock probe .text 0x6058 and RM callback 0x6310; explicit SRCU teardown. */
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include "mitee_msgq_notifier.h"

static int mitee_msgq_rm_notify(struct notifier_block *block,
				unsigned long event, void *data)
{
	struct mitee_msgq_notifier *notifier;
	const struct gh_rm_notif_vm_status_payload *status = data;
	int ret;

	if (event != GH_RM_NOTIF_VM_STATUS || !status)
		return NOTIFY_DONE;
	if (status->vm_status != GH_RM_VM_STATUS_READY &&
	    status->vm_status != GH_RM_VM_STATUS_RESET)
		return NOTIFY_DONE;
	notifier = container_of(block, struct mitee_msgq_notifier, block);
	ret = mitee_msgq_control_vm_status(notifier->control, status->vmid,
					 status->vm_status);
	if (ret)
		WRITE_ONCE(notifier->last_error, ret);
	/* Errors must not prevent other RM clients from receiving this status. */
	return NOTIFY_OK;
}

int mitee_msgq_notifier_start(struct mitee_msgq_notifier *notifier,
			      struct mitee_msgq_control *control)
{
	int ret;

	if (!notifier || !control || !control->transport)
		return -EINVAL;
	if (notifier->registered)
		return -EBUSY;
	if (READ_ONCE(control->transport->closed))
		return -ESHUTDOWN;
	notifier->control = control;
	notifier->block.notifier_call = mitee_msgq_rm_notify;
	notifier->block.priority = INT_MAX;
	WRITE_ONCE(notifier->last_error, 0);
	/* All callback dependencies must exist before publishing the notifier. */
	ret = gh_rm_register_notifier(&notifier->block);
	if (ret) {
		WRITE_ONCE(notifier->last_error, ret);
		return ret;
	}
	notifier->registered = true;
	return 0;
}

int mitee_msgq_notifier_stop(struct mitee_msgq_notifier *notifier)
{
	int ret;

	if (!notifier || !notifier->control)
		return -EINVAL;
	/* Release blocked message queue IO before waiting for SRCU callbacks. */
	mitee_msgq_control_stop(notifier->control, -ESHUTDOWN);
	if (!notifier->registered)
		return 0;
	ret = gh_rm_unregister_notifier(&notifier->block);
	if (ret) {
		WRITE_ONCE(notifier->last_error, ret);
		return ret;
	}
	notifier->registered = false;
	return 0;
}
