// SPDX-License-Identifier: GPL-2.0-only
/* Packet fields recovered from haotian .text 0x58ac and 0x6458. */
#include <linux/bitops.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include "mitee_msgq_protocol.h"

static int mitee_msgq_check_header(const void *buffer, size_t size)
{
	const u8 *bytes = buffer;
	u32 payload_size;

	if (!buffer || size < MITEE_MSGQ_HEADER_SIZE ||
	    size > MITEE_MSGQ_MAX_SIZE)
		return -EINVAL;
	if (get_unaligned_le64(bytes) != MITEE_MSGQ_MAGIC)
		return -EPROTO;
	payload_size = get_unaligned_le32(bytes + 12);
	if (payload_size > size - MITEE_MSGQ_HEADER_SIZE)
		return -EMSGSIZE;
	return 0;
}

int mitee_msgq_pack_call(void *buffer, size_t capacity,
			 const union mitee_call_args *args)
{
	u8 *bytes = buffer;
	int i;

	if (!buffer || !args || capacity < MITEE_MSGQ_CALL_SIZE)
		return -EINVAL;
	memset(bytes, 0, MITEE_MSGQ_CALL_SIZE);
	put_unaligned_le64(MITEE_MSGQ_MAGIC, bytes);
	put_unaligned_le32(args->words[0] & BIT_ULL(31) ?
			   MITEE_MSGQ_CALL : MITEE_MSGQ_FASTCALL, bytes + 8);
	put_unaligned_le32(sizeof(args->words), bytes + 12);
	put_unaligned_le32(MITEE_MSGQ_ACK, bytes + 16);
	for (i = 0; i < ARRAY_SIZE(args->words); i++)
		put_unaligned_le64(args->words[i], bytes + 40 + i * 8);
	return 0;
}

int mitee_msgq_unpack_reply(const void *buffer, size_t size,
			    enum mitee_msgq_type *type,
			    union mitee_call_args *args)
{
	const u8 *bytes = buffer;
	u32 msg_type;
	int ret, i;

	if (!type || !args)
		return -EINVAL;
	ret = mitee_msgq_check_header(buffer, size);
	if (ret)
		return ret;
	msg_type = get_unaligned_le32(bytes + 8);
	if (msg_type != MITEE_MSGQ_REPLY && msg_type != MITEE_MSGQ_FASTCALL_REPLY)
		return -EPROTO;
	if (get_unaligned_le32(bytes + 12) != sizeof(args->words))
		return -EMSGSIZE;
	for (i = 0; i < ARRAY_SIZE(args->words); i++)
		args->words[i] = get_unaligned_le64(bytes + 40 + i * 8);
	*type = msg_type;
	return 0;
}

int mitee_msgq_unpack_control(const void *buffer, size_t size, u32 *msg_id)
{
	const u8 *bytes = buffer;
	u32 id;
	int ret;

	if (!msg_id)
		return -EINVAL;
	ret = mitee_msgq_check_header(buffer, size);
	if (ret)
		return ret;
	if (get_unaligned_le32(bytes + 8) != MITEE_MSGQ_CONTROL ||
	    (get_unaligned_le32(bytes + 16) >> 16) != MITEE_MSGQ_SERVER_ID)
		return -EPROTO;
	if (get_unaligned_le32(bytes + 12))
		return -EMSGSIZE;
	id = get_unaligned_le32(bytes + 20);
	if (id > 2)
		return -EOPNOTSUPP;
	*msg_id = id;
	return 0;
}

int mitee_msgq_pack_control_reply(void *buffer, size_t capacity,
				 const void *request, size_t request_size,
				 const union mitee_call_args *args)
{
	u8 *bytes = buffer;
	u32 msg_id;
	int ret, i;

	if (!buffer || capacity < (args ? MITEE_MSGQ_CALL_SIZE : MITEE_MSGQ_HEADER_SIZE))
		return -EINVAL;
	ret = mitee_msgq_unpack_control(request, request_size, &msg_id);
	if (ret)
		return ret;
	/* Stock acknowledges id 0 and sends two fastcalls in response to id 1. */
	if (msg_id != (args ? 1 : 0))
		return -EINVAL;
	memmove(bytes, request, MITEE_MSGQ_HEADER_SIZE);
	put_unaligned_le32(get_unaligned_le32(bytes + 16) | MITEE_MSGQ_ACK, bytes + 16);
	if (args) {
		put_unaligned_le32(MITEE_MSGQ_FASTCALL, bytes + 8);
		put_unaligned_le32(sizeof(args->words), bytes + 12);
		for (i = 0; i < ARRAY_SIZE(args->words); i++)
			put_unaligned_le64(args->words[i], bytes + 40 + i * 8);
	}
	return 0;
}
