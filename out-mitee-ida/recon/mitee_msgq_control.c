// SPDX-License-Identifier: GPL-2.0-only
#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/string.h>
#include "mitee_msgq_control.h"

extern int ghd_rm_get_vmid(u32 vm_name, u16 *vmid);
extern int mitee_msgq_share_mem_contiguous(struct mitee_memparcel *mem);
extern int mitee_msgq_unshare_mem_contiguous(struct mitee_memparcel *mem);

int mitee_msgq_control_init(struct mitee_msgq_control *control,
			    struct mitee_msgq_transport *transport,
			    enum gh_vm_names peer_name, u32 label)
{
	if (!control || !transport || (u32)peer_name > GH_OEM_VM)
		return -EINVAL;
	memset(control, 0, sizeof(*control));
	mutex_init(&control->lock);
	control->asoc = transport;
	control->peer_name = peer_name;
	control->static_mem.base = transport->static_pa;
	control->static_mem.size = transport->static_size;
	control->static_mem.persistent_ram_zone = label;
	return 0;
}

int mitee_msgq_control_vm_status(struct mitee_msgq_control *control,
				 u16 vm_id, u8 status)
{
	int ret;
	u16 peer_vmid = 0;
	u16 primary_vmid = 0;

	if (!control)
		return -EINVAL;
	if (status == 2) {
		mutex_lock(&control->lock);
		ret = ghd_rm_get_vmid(control->peer_name, &peer_vmid);
		if (ret)
			goto out;
		if (peer_vmid == vm_id) {
			if (control->stopped || READ_ONCE(control->asoc->closed)) {
				ret = -ESHUTDOWN;
				goto out;
			}
			if (control->static_mem.shared) {
				ret = 0;
				goto out;
			}
			ret = ghd_rm_get_vmid(GH_PRIMARY_VM, &primary_vmid);
			if (ret)
				goto out;
			control->static_mem.self_vmid = primary_vmid;
			control->static_mem.peer_vmid = peer_vmid;
			smp_store_release(&control->peer_known, true);
			ret = mitee_msgq_share_mem_contiguous(&control->static_mem);
			if (!ret)
				ret = mitee_msgq_transport_set_state(control->asoc, 1);
			if (ret) {
				control->stopped = true;
				mitee_msgq_transport_stop(control->asoc, ret);
				goto out;
			}
		}
		ret = 0;
out:
		mutex_unlock(&control->lock);
		return ret;
	}
	if (status != 11)
		return 0;
	if (smp_load_acquire(&control->peer_known)) {
		peer_vmid = control->static_mem.peer_vmid;
		if (peer_vmid == vm_id) {
			mitee_msgq_transport_stop(control->asoc, -ESHUTDOWN);
			mutex_lock(&control->lock);
			control->stopped = true;
			mutex_unlock(&control->lock);
		}
		return 0;
	}
	ret = ghd_rm_get_vmid(control->peer_name, &peer_vmid);
	if (ret)
		return ret;
	if (peer_vmid == vm_id) {
		mitee_msgq_transport_stop(control->asoc, -ESHUTDOWN);
		mutex_lock(&control->lock);
		control->stopped = true;
		mutex_unlock(&control->lock);
	}
	return 0;
}

void mitee_msgq_control_stop(struct mitee_msgq_control *control, int err)
{
	if (!control)
		return;
	mitee_msgq_transport_stop(control->asoc, err);
	mutex_lock(&control->lock);
	control->stopped = true;
	mutex_unlock(&control->lock);
}

int mitee_msgq_control_register(struct mitee_msgq_control *control,
				const void *buf, size_t len)
{
	union mitee_call_args reply = {};
	u8 req_reply[80] = {};
	int ret;
	u64 queue_pa = 0, queue_size = 0;

	ret = mitee_msgq_transport_freeze_queue(control->asoc, &queue_pa, &queue_size);
	if (ret)
		return ret;
	control->queue_mem.base = queue_pa;
	control->queue_mem.size = queue_size;
	control->queue_mem.self_vmid = control->static_mem.self_vmid;
	control->queue_mem.peer_vmid = control->static_mem.peer_vmid;

	reply.keys[0] = 5;
	reply.keys[1] = control->static_mem.base;
	reply.keys[2] = 0x200000;
	reply.keys[3] = control->static_mem.handle;
	reply.keys[4] = control->static_mem.persistent_ram_zone;
	ret = mitee_msgq_pack_control_reply(req_reply, sizeof(req_reply), buf, len, &reply);
	if (ret)
		return ret;
	ret = mitee_msgq_transport_send_control(control->asoc, req_reply, 80);
	if (ret)
		return ret;
	usleep_range_state(5000, 5500, 2);
	ret = mitee_msgq_share_mem_contiguous(&control->queue_mem);
	if (ret)
		return ret;

	reply.keys[0] = 12;
	reply.keys[1] = queue_pa;
	reply.keys[2] = queue_size;
	reply.keys[3] = control->queue_mem.handle;
	reply.keys[4] = control->queue_mem.persistent_ram_zone;
	ret = mitee_msgq_pack_control_reply(req_reply, sizeof(req_reply), buf, len, &reply);
	if (ret)
		return ret;
	ret = mitee_msgq_transport_send_control(control->asoc, req_reply, 80);
	if (ret)
		return ret;
	control->registration_sent = true;
	return 0;
}

int mitee_msgq_control_receive(struct mitee_msgq_control *control,
			       const void *buf, size_t len)
{
	union mitee_call_args reply = {};
	u32 cmd = 0;
	struct mitee_msgq_transport *transport;
	u32 state;
	int ret;

	if (!control)
		return -EINVAL;
	ret = mitee_msgq_unpack_control(buf, len, &cmd);
	if (ret)
		return ret;
	mutex_lock(&control->lock);
	transport = control->asoc;
	state = transport->vm_state;
	if (control->stopped || transport->closed) {
		ret = -ESHUTDOWN;
		goto out;
	}
	if (!control->static_mem.shared || state == 0) {
		ret = -EAGAIN;
		goto out;
	}
	if (cmd == 2) {
		if (state == 2 && control->registration_sent) {
			ret = mitee_msgq_transport_set_state(transport, 3);
			if (!ret)
				goto out;
			goto fail;
		}
	} else if (cmd == 1) {
		if (state == 2 && !control->registration_sent) {
			ret = mitee_msgq_control_register(control, buf, len);
			if (!ret)
				goto out;
			goto fail;
		}
	} else if (cmd == 0 && state == 1) {
		ret = mitee_msgq_pack_control_reply(reply.keys, sizeof(reply), buf, len, NULL);
		if (!ret)
			ret = mitee_msgq_transport_send_control(transport, reply.keys, 40);
		if (ret)
			goto fail;
		ret = mitee_msgq_transport_set_state(transport, 2);
		if (!ret)
			goto out;
		goto fail;
	}
	ret = -EPROTO;
fail:
	control->stopped = true;
	mitee_msgq_transport_stop(transport, ret);
out:
	mutex_unlock(&control->lock);
	return ret;
}

int mitee_msgq_control_reclaim(struct mitee_msgq_control *control)
{
	int ret;

	if (!control)
		return -EINVAL;
	mutex_lock(&control->lock);
	if (control->stopped && control->asoc->closed) {
		if ((!control->queue_mem.shared && !control->queue_mem.assigned) ||
		    !(ret = mitee_msgq_unshare_mem_contiguous(&control->queue_mem))) {
			if (control->static_mem.shared || control->static_mem.assigned)
				ret = mitee_msgq_unshare_mem_contiguous(&control->static_mem);
			else
				ret = 0;
		}
	} else {
		ret = -EBUSY;
	}
	mutex_unlock(&control->lock);
	return ret;
}

