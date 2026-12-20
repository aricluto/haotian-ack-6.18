// SPDX-License-Identifier: GPL-2.0-only
/* Stock RM callback 0x6310 and control receive path 0x65f4..0x67e0. */
#include <linux/compiler.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/string.h>
#include "mitee_msgq_control.h"

int mitee_msgq_control_init(struct mitee_msgq_control *control,
			  struct mitee_msgq_transport *transport,
			  enum gh_vm_names peer_name, gh_label_t label)
{
	if (!control || !transport || peer_name < GH_SELF_VM || peer_name >= GH_VM_MAX)
		return -EINVAL;
	memset(control, 0, sizeof(*control));
	mutex_init(&control->lock);
	control->transport = transport;
	control->peer_name = peer_name;
	control->static_mem.pa = transport->static_pa;
	control->static_mem.size = transport->static_size;
	control->static_mem.label = label;
	return 0;
}

static void mitee_msgq_control_stop_locked(struct mitee_msgq_control *control, int error)
{
	control->stopped = true;
	mitee_msgq_transport_stop(control->transport, error);
}

int mitee_msgq_control_vm_status(struct mitee_msgq_control *control,
			       gh_vmid_t vmid, u8 status)
{
	gh_vmid_t self, peer;
	int ret;

	if (!control)
		return -EINVAL;
	if (status != GH_RM_VM_STATUS_READY && status != GH_RM_VM_STATUS_RESET)
		return 0;
	/* RESET must cancel blocked handshake IO before taking the control lock. */
	if (status == GH_RM_VM_STATUS_RESET) {
		/* Pairs with READY publication before reading the cached peer VMID. */
		if (smp_load_acquire(&control->peer_known)) {
			peer = READ_ONCE(control->static_mem.peer_vmid);
		} else {
			ret = ghd_rm_get_vmid(control->peer_name, &peer);
			if (ret)
				return ret;
		}
		if (peer == vmid)
			mitee_msgq_control_stop(control, -ESHUTDOWN);
		return 0;
	}
	mutex_lock(&control->lock);
	ret = ghd_rm_get_vmid(control->peer_name, &peer);
	if (ret)
		goto out;
	if (peer != vmid) {
		ret = 0;
		goto out;
	}
	if (control->stopped || READ_ONCE(control->transport->closed)) {
		ret = -ESHUTDOWN;
		goto out;
	}
	if (control->static_mem.shared) {
		ret = 0;
		goto out;
	}
	ret = ghd_rm_get_vmid(GH_PRIMARY_VM, &self);
	if (ret)
		goto out;
	control->static_mem.self_vmid = self;
	WRITE_ONCE(control->static_mem.peer_vmid, peer);
	/* Publish the VMID before asynchronous RESET reads it. */
	smp_store_release(&control->peer_known, true);
	ret = mitee_msgq_share_mem_contiguous(&control->static_mem);
	if (!ret)
		ret = mitee_msgq_transport_set_state(control->transport, 1);
	if (ret)
		mitee_msgq_control_stop_locked(control, ret);
out:
	mutex_unlock(&control->lock);
	return ret;
}

static int mitee_msgq_control_register(struct mitee_msgq_control *control,
				      const void *request, size_t size)
{
	struct mitee_msgq_transport *transport = control->transport;
	union mitee_call_args args = { .words = {
		5, control->static_mem.pa, MITEE_MSGQ_STATIC_SIZE,
		control->static_mem.handle, control->static_mem.label,
	} };
	u8 packet[MITEE_MSGQ_CALL_SIZE];
	u64 pa, queue_size;
	int ret;

	ret = mitee_msgq_transport_freeze_queue(transport, &pa, &queue_size);
	if (ret)
		return ret;
	control->queue_mem.pa = pa;
	control->queue_mem.size = queue_size;
	control->queue_mem.self_vmid = control->static_mem.self_vmid;
	control->queue_mem.peer_vmid = control->static_mem.peer_vmid;
	/* Stock resets the queue share label to zero in local command 12. */
	control->queue_mem.label = 0;
	ret = mitee_msgq_pack_control_reply(packet, sizeof(packet), request, size, &args);
	if (ret)
		return ret;
	ret = mitee_msgq_transport_send_control(transport, packet, sizeof(packet));
	if (ret)
		return ret;
	usleep_range(5000, 5500);
	ret = mitee_msgq_share_mem_contiguous(&control->queue_mem);
	if (ret)
		return ret;
	args.words[0] = MITEE_CMD_REGISTER_QUEUE;
	args.words[1] = pa;
	args.words[2] = queue_size;
	args.words[3] = control->queue_mem.handle;
	args.words[4] = control->queue_mem.label;
	ret = mitee_msgq_pack_control_reply(packet, sizeof(packet), request, size, &args);
	if (!ret)
		ret = mitee_msgq_transport_send_control(transport, packet, sizeof(packet));
	if (!ret)
		control->registration_sent = true;
	return ret;
}

int mitee_msgq_control_receive(struct mitee_msgq_control *control,
			      const void *buffer, size_t size)
{
	u8 ack[MITEE_MSGQ_HEADER_SIZE];
	u32 id, state;
	int ret;

	if (!control)
		return -EINVAL;
	ret = mitee_msgq_unpack_control(buffer, size, &id);
	if (ret)
		return ret;
	mutex_lock(&control->lock);
	state = READ_ONCE(control->transport->vm_state);
	if (control->stopped || READ_ONCE(control->transport->closed)) {
		ret = -ESHUTDOWN;
		goto out;
	}
	if (!control->static_mem.shared || state < 1) {
		ret = -EAGAIN;
		goto out;
	}
	ret = -EPROTO;
	switch (id) {
	case 0:
		if (state != 1)
			break;
		ret = mitee_msgq_pack_control_reply(ack, sizeof(ack), buffer, size, NULL);
		if (!ret)
			ret = mitee_msgq_transport_send_control(control->transport, ack, sizeof(ack));
		if (!ret)
			ret = mitee_msgq_transport_set_state(control->transport, 2);
		break;
	case 1:
		if (state != 2 || control->registration_sent)
			break;
		ret = mitee_msgq_control_register(control, buffer, size);
		break;
	case 2:
		if (state != 2 || !control->registration_sent)
			break;
		ret = mitee_msgq_transport_set_state(control->transport, 3);
		break;
	}
	if (ret)
		mitee_msgq_control_stop_locked(control, ret);
out:
	mutex_unlock(&control->lock);
	return ret;
}

int mitee_msgq_control_reclaim(struct mitee_msgq_control *control)
{
	int ret = 0;

	if (!control)
		return -EINVAL;
	mutex_lock(&control->lock);
	if (!control->stopped || !READ_ONCE(control->transport->closed)) {
		ret = -EBUSY;
		goto out;
	}
	if (control->queue_mem.shared || control->queue_mem.assigned)
		ret = mitee_msgq_unshare_mem_contiguous(&control->queue_mem);
	if (!ret && (control->static_mem.shared || control->static_mem.assigned))
		ret = mitee_msgq_unshare_mem_contiguous(&control->static_mem);
out:
	mutex_unlock(&control->lock);
	return ret;
}

void mitee_msgq_control_stop(struct mitee_msgq_control *control, int error)
{
	if (!control)
		return;
	/* A handshake may hold control->lock while blocked in gh_msgq_send. */
	mitee_msgq_transport_stop(control->transport, error);
	mutex_lock(&control->lock);
	control->stopped = true;
	mutex_unlock(&control->lock);
}
