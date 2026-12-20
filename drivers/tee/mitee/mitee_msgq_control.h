/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_CONTROL_H
#define _MITEE_MSGQ_CONTROL_H

#include "mitee_gunyah.h"
#include "mitee_msgq_transport.h"

struct mitee_msgq_control {
	struct mutex lock;
	struct mitee_msgq_transport *transport;
	struct mitee_memparcel static_mem;
	struct mitee_memparcel queue_mem;
	enum gh_vm_names peer_name;
	bool registration_sent;
	bool stopped;
	bool peer_known;
};

int mitee_msgq_control_init(struct mitee_msgq_control *control,
			  struct mitee_msgq_transport *transport,
			  enum gh_vm_names peer_name, gh_label_t label);
/* The RM notifier adapter forwards only GH_RM_NOTIF_VM_STATUS payloads here. */
int mitee_msgq_control_vm_status(struct mitee_msgq_control *control,
			       gh_vmid_t vmid, u8 status);
int mitee_msgq_control_receive(struct mitee_msgq_control *control,
			      const void *buffer, size_t size);
void mitee_msgq_control_stop(struct mitee_msgq_control *control, int error);
/* Owner must stop and drain all transport/backing-memory users before reclaim. */
int mitee_msgq_control_reclaim(struct mitee_msgq_control *control);
#endif
