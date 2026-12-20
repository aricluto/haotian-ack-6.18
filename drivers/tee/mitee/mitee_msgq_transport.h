/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_TRANSPORT_H
#define _MITEE_MSGQ_TRANSPORT_H

#include "mitee_msgq_replies.h"

#define MITEE_MSGQ_STATIC_SIZE 0x200000ULL

/* Private source structure; no claim of ABI compatibility with stock context. */
struct mitee_msgq_transport {
	struct mutex send_lock;
	struct mutex fast_lock;
	struct mitee_msgq_replies replies;
	void *msgq_desc;
	u64 static_pa;
	u64 static_size;
	u64 queue_pa;
	u64 queue_size;
	u32 vm_state;
	bool closed;
	bool queue_frozen;
};

int mitee_msgq_transport_init(struct mitee_msgq_transport *transport,
			      void *msgq_desc, u64 pa, u64 size);
/* Lifecycle owner supplies states 1/2/3 after completing the actual handshake. */
int mitee_msgq_transport_set_state(struct mitee_msgq_transport *transport, u32 state);
int mitee_msgq_round_trip_call(struct mitee_msgq_transport *transport,
			      union mitee_call_args *args);
int mitee_msgq_transport_receive(struct mitee_msgq_transport *transport,
				 const void *buffer, size_t size);
/* Control owner sends already validated encoded packets during handshake. */
int mitee_msgq_transport_send_control(struct mitee_msgq_transport *transport,
				     void *buffer, size_t size);
int mitee_msgq_transport_freeze_queue(struct mitee_msgq_transport *transport,
				     u64 *pa, u64 *size);
/* Stop wakes calls but does not unregister Gunyah or free memory. Drain first. */
void mitee_msgq_transport_stop(struct mitee_msgq_transport *transport, int error);
#endif
