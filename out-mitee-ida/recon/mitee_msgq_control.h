/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_CONTROL_H
#define _MITEE_MSGQ_CONTROL_H
#include <linux/mutex.h>
#include <linux/types.h>
#include "mitee_msgq_ops.h"

enum gh_vm_names {
	GH_SELF_VM = 0,
	GH_PRIMARY_VM = 1,
	GH_TRUSTED_VM = 2,
	GH_CPUSYS_VM = 3,
	GH_OEM_VM = 4,
	GH_VM_MAX = 5,
};

struct mitee_memparcel {
	phys_addr_t base;
	size_t size;
	u16 self_vmid;
	u16 peer_vmid;
	u32 persistent_ram_zone;
	u32 handle;
	bool assigned;
	bool shared;
};

struct mitee_msgq_control {
	struct mutex lock;
	struct mitee_msgq_transport *asoc;
	struct mitee_memparcel static_mem;
	struct mitee_memparcel queue_mem;
	enum gh_vm_names peer_name;
	bool registration_sent;
	bool stopped;
	bool peer_known;
};

int mitee_msgq_control_init(struct mitee_msgq_control *control,
			    struct mitee_msgq_transport *transport,
			    enum gh_vm_names peer_name, u32 label);
int mitee_msgq_control_vm_status(struct mitee_msgq_control *control,
				 u16 vm_id, u8 status);
void mitee_msgq_control_stop(struct mitee_msgq_control *control, int err);
int mitee_msgq_control_receive(struct mitee_msgq_control *control,
			       const void *buf, size_t len);
int mitee_msgq_control_register(struct mitee_msgq_control *control,
				const void *buf, size_t len);
int mitee_msgq_control_reclaim(struct mitee_msgq_control *control);

#endif
