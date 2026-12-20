/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_PROTOCOL_H
#define _MITEE_MSGQ_PROTOCOL_H

#include "mitee_recovered.h"

#define MITEE_MSGQ_MAGIC 0x5147534d4f414958ULL
#define MITEE_MSGQ_HEADER_SIZE 40U
#define MITEE_MSGQ_CALL_SIZE 80U
#define MITEE_MSGQ_MAX_SIZE 240U
#define MITEE_MSGQ_ACK 0x8000U
#define MITEE_MSGQ_SERVER_ID 0x8000U

enum mitee_msgq_type {
	MITEE_MSGQ_CONTROL = 0,
	MITEE_MSGQ_FASTCALL = 2,
	MITEE_MSGQ_CALL = 3,
	MITEE_MSGQ_REPLY = 4,
	MITEE_MSGQ_FASTCALL_REPLY = 5,
};

/* These are packet codecs; VM lifecycle and reply dispatch live elsewhere. */
int mitee_msgq_pack_call(void *buffer, size_t capacity,
			 const union mitee_call_args *args);
int mitee_msgq_unpack_reply(const void *buffer, size_t size,
			    enum mitee_msgq_type *type,
			    union mitee_call_args *args);
int mitee_msgq_unpack_control(const void *buffer, size_t size, u32 *msg_id);
int mitee_msgq_pack_control_reply(void *buffer, size_t capacity,
				 const void *request, size_t request_size,
				 const union mitee_call_args *args);
#endif
