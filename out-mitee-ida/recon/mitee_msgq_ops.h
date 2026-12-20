/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_OPS_H
#define _MITEE_MSGQ_OPS_H
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_call.h"

enum mitee_msgq_type {
	MITEE_MSGQ_CONTROL = 0,
	MITEE_MSGQ_FASTCALL = 2,
	MITEE_MSGQ_CALL = 3,
	MITEE_MSGQ_REPLY = 4,
	MITEE_MSGQ_FASTCALL_REPLY = 5,
};

struct mitee_msgq_replies {
	spinlock_t lock;
	wait_queue_head_t event_wait;
	wait_queue_head_t fast_wait;
	union mitee_call_args events[32];
	union mitee_call_args fast;
	u32 head;
	u32 tail;
	bool fast_valid;
	int last_error;
};

struct mitee_msgq_transport {
	struct mutex lock;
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

int mitee_msgq_pack_call(void *buf, size_t len, const union mitee_call_args *args);
int mitee_msgq_unpack_reply(const void *buf, size_t len, u32 *type,
			    union mitee_call_args *out);
int mitee_msgq_unpack_control(const void *buf, size_t len, u32 *cmd);
int mitee_msgq_pack_control_reply(void *out, size_t out_len,
				  const void *req, size_t req_len,
				  const union mitee_call_args *reply);
void mitee_msgq_replies_init(struct mitee_msgq_replies *replies);
int mitee_msgq_replies_push(struct mitee_msgq_replies *replies,
			    enum mitee_msgq_type type,
			    const union mitee_call_args *args);
int mitee_msgq_replies_try_pop(struct mitee_msgq_replies *replies,
			       enum mitee_msgq_type type,
			       union mitee_call_args *args);
int mitee_msgq_replies_wait(struct mitee_msgq_replies *replies,
			    enum mitee_msgq_type type,
			    union mitee_call_args *args);
void mitee_msgq_replies_stop(struct mitee_msgq_replies *replies, int err);
int mitee_msgq_transport_set_state(struct mitee_msgq_transport *transport, u32 state);
void mitee_msgq_transport_stop_locked(struct mitee_msgq_transport *transport, int err);
int mitee_msgq_transport_init(struct mitee_msgq_transport *transport, void *msgq_desc,
			      u64 static_pa, u64 static_size);
void mitee_msgq_transport_stop(struct mitee_msgq_transport *transport, int err);
int mitee_msgq_transport_receive(struct mitee_msgq_transport *transport,
				 const void *buf, size_t len);
int mitee_msgq_transport_send_control(struct mitee_msgq_transport *transport,
				      const void *buf, size_t len);
int mitee_msgq_transport_freeze_queue(struct mitee_msgq_transport *transport,
				      u64 *pa_out, u64 *size_out);

#endif
