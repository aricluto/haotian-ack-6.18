#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <linux/errno.h>
#include "mitee_call.h"
#include "mitee_smc_notify.h"
#include "mitee_msgq_ops.h"
#include "mitee_shm.h"

/* ---- fake kernel side hooks ---- */
static int send_ret;
static int send_calls;
static u8 sent_buf[256];
static size_t sent_len;
static unsigned long sent_flags;
static int cancel_calls;

int gh_msgq_cancel(void *msgq)
{
	(void)msgq;
	cancel_calls++;
	return 0;
}

int gh_msgq_send(void *msgq, const void *buf, size_t len, unsigned long flags)
{
	(void)msgq;
	send_calls++;
	if (len <= sizeof(sent_buf))
		memcpy(sent_buf, buf, len);
	sent_len = len;
	sent_flags = flags;
	return send_ret;
}

static void reset_msgq_hooks(void)
{
	send_ret = 0;
	send_calls = 0;
	sent_len = 0;
	sent_flags = 0;
	cancel_calls = 0;
	memset(sent_buf, 0, sizeof(sent_buf));
}

/* ---- fake smc notify callback ---- */
#define MAX_NOTIFY_CALLS 16
static union mitee_call_args notify_args[MAX_NOTIFY_CALLS];
static int notify_calls;
static int notify_ret;
static int notify_fail_at;
static int notify_clear_at;

static int notify_fn(union mitee_call_args *a)
{
	if (notify_calls < MAX_NOTIFY_CALLS)
		notify_args[notify_calls] = *a;
	notify_calls++;
	if (notify_calls == notify_clear_at)
		mitee_smc_notify_init(NULL);
	if (notify_ret)
		return notify_ret;
	if (notify_fail_at && notify_calls == notify_fail_at)
		return -EIO;
	/* echo marker into key 0 so connect() can hand it back */
	a->keys[0] = 0x1234;
	return 0;
}

static void reset_notify_hooks(void)
{
	notify_calls = 0;
	notify_ret = 0;
	notify_fail_at = 0;
	notify_clear_at = 0;
	memset(notify_args, 0, sizeof(notify_args));
}

static void put_u32(void *p, size_t off, u32 v)
{
	memcpy((u8 *)p + off, &v, sizeof(v));
}

static void put_u64(void *p, size_t off, u64 v)
{
	memcpy((u8 *)p + off, &v, sizeof(v));
}

static u32 get_u32(const void *p, size_t off)
{
	u32 v;

	memcpy(&v, (const u8 *)p + off, sizeof(v));
	return v;
}

static u64 get_u64(const void *p, size_t off)
{
	u64 v;

	memcpy(&v, (const u8 *)p + off, sizeof(v));
	return v;
}

#define MSG_MAGIC 0x5147534D4F414958ULL

static void build_control_req(u8 *buf, u32 cmd, u32 flags)
{
	memset(buf, 0, 80);
	put_u64(buf, 0, MSG_MAGIC);
	put_u32(buf, 8, MITEE_MSGQ_CONTROL);
	put_u32(buf, 12, 0);
	put_u32(buf, 16, flags);
	put_u32(buf, 20, cmd);
}

static void build_reply_frame(u8 *buf, size_t len, u32 type, u32 payload_len,
			      const union mitee_call_args *args)
{
	memset(buf, 0, len);
	put_u64(buf, 0, MSG_MAGIC);
	put_u32(buf, 8, type);
	put_u32(buf, 12, payload_len);
	if (args && len >= 80)
		memcpy(buf + 40, args, 40);
}

static void test_smc_notify(void)
{
	u8 data[60];
	u8 expected_tail[24];
	int i;

	reset_notify_hooks();
	mitee_smc_notify_init(notify_fn);

	/* connect: success echoes key 0, failure returns the error */
	assert(mitee_smc_notify_connect(0x12, 0xabcdef01) == 0x1234);
	assert(notify_calls == 1);
	assert(notify_args[0].keys[0] == 13);
	assert(notify_args[0].keys[1] ==
	       (0xabcdef01ULL | (0x12ULL << 32) | 0x10000000000ULL));
	for (i = 2; i < 5; i++)
		assert(notify_args[0].keys[i] == 0);

	notify_calls = 0;
	notify_ret = -EIO;
	assert((u32)mitee_smc_notify_connect(1, 2) == (u32)-EIO);
	assert(notify_calls == 1);
	notify_ret = 0;

	/* signal */
	notify_calls = 0;
	assert(mitee_smc_notify_signal(0x12, 0xabcdef01, 0x5a) == 0);
	assert(notify_calls == 1);
	assert(notify_args[0].keys[0] == 13);
	assert(notify_args[0].keys[1] ==
	       (0xabcdef01ULL | (0x12ULL << 32) | 0x1020000000000ULL));
	assert(notify_args[0].keys[2] == 0x5a);
	assert(notify_args[0].keys[3] == 0 && notify_args[0].keys[4] == 0);

	notify_calls = 0;
	notify_ret = -EPROTO;
	assert(mitee_smc_notify_signal(1, 2, 3) == -EPROTO);
	assert(notify_calls == 1);
	notify_ret = 0;

	/* data: NULL src with non-zero size is rejected */
	notify_calls = 0;
	assert(mitee_smc_notify_data(1, 2, NULL, 1) == -EINVAL);
	assert(notify_calls == 0);
	assert(mitee_smc_notify_data(1, 2, NULL, 0) == 0);
	assert(notify_calls == 1);
	notify_calls = 0;

	/* data: 50-byte transfer split into 24 + 24 + 2 */
	notify_calls = 0;
	for (i = 0; i < 50; i++)
		data[i] = (u8)(i + 1);
	assert(mitee_smc_notify_data(0x12, 0xabcdef01, data, 50) == 0);
	assert(notify_calls == 3);
	assert(notify_args[0].keys[0] == 13);
	assert(notify_args[0].keys[1] ==
	       (0xabcdef01ULL | (0x12ULL << 32) | ((u64)50 << 48) |
		0x40000000000ULL));
	assert(notify_args[1].keys[1] ==
	       (0xabcdef01ULL | (0x12ULL << 32) | ((u64)24 << 48) |
		0x30000000000ULL));
	assert(notify_args[2].keys[1] ==
	       (0xabcdef01ULL | (0x12ULL << 32) | ((u64)2 << 48) |
		0x30000000000ULL));
	{
		/* key 2..4 hold the 24-byte chunk; tail bytes are the stale
		 * bytes from the previous chunk, matching the stock buffer reuse.
		 */
		u8 chunk1[24], chunk2[24], chunk3[24];
		memcpy(chunk1, &notify_args[0].keys[2], 24);
		memcpy(chunk2, &notify_args[1].keys[2], 24);
		memcpy(chunk3, &notify_args[2].keys[2], 24);
		assert(memcmp(chunk1, data, 24) == 0);
		assert(memcmp(chunk2, data + 24, 24) == 0);
		memcpy(expected_tail, chunk2, 24);
		memcpy(expected_tail, data + 48, 2);
		assert(memcmp(chunk3, expected_tail, 24) == 0);
	}

	/* 24 bytes fits one chunk; 25 bytes takes a second chunk */
	notify_calls = 0;
	assert(mitee_smc_notify_data(1, 2, data, 24) == 0);
	assert(notify_calls == 1);
	notify_calls = 0;
	assert(mitee_smc_notify_data(1, 2, data, 25) == 0);
	assert(notify_calls == 2);
	assert(notify_args[1].keys[1] == (2ULL | (1ULL << 32) |
					 ((u64)1 << 48) | 0x30000000000ULL));

	/* error on the second chunk is returned */
	notify_calls = 0;
	notify_fail_at = 2;
	assert(mitee_smc_notify_data(1, 2, data, 50) == -EIO);
	assert(notify_calls == 2);
	notify_fail_at = 0;

	/* notify_call cleared mid-transfer: next chunk returns -ENODEV */
	notify_calls = 0;
	notify_clear_at = 1;
	assert(mitee_smc_notify_data(1, 2, data, 50) == -ENODEV);
	assert(notify_calls == 1);
	notify_clear_at = 0;

	reset_notify_hooks();
	mitee_smc_notify_init(notify_fn);
	notify_calls = 0;
	assert(mitee_smc_notify_data(1, 2, NULL, 0) == 0);
	assert(notify_calls == 1);
	assert(notify_args[0].keys[1] == (2ULL | (1ULL << 32) |
					 0x40000000000ULL));
	{
		u8 zero[24] = { 0 };
		assert(memcmp(&notify_args[0].keys[2], zero, 24) == 0);
	}

	/* NULL callback */
	mitee_smc_notify_init(NULL);
	assert(mitee_smc_notify_signal(0x12, 1, 2) == -ENODEV);
	assert((u32)mitee_smc_notify_connect(0x12, 1) == (u32)-ENODEV);
	assert(mitee_smc_notify_data(1, 2, data, 1) == -ENODEV);
}

static void test_msgq_pack_unpack(void)
{
	union mitee_call_args args = {};
	union mitee_call_args out_args = {};
	u8 buf[256];
	u8 out[96];
	u32 type, cmd;
	int i;

	/* pack_call */
	args.keys[0] = 7;
	args.keys[1] = 0x11;
	args.keys[2] = 0x22;
	args.keys[3] = 0x33;
	args.keys[4] = 0x44;
	assert(mitee_msgq_pack_call(buf, 79, &args) == -EINVAL);
	assert(mitee_msgq_pack_call(NULL, 80, &args) == -EINVAL);
	assert(mitee_msgq_pack_call(buf, 80, NULL) == -EINVAL);
	assert(mitee_msgq_pack_call(buf, sizeof(buf), &args) == 0);
	assert(get_u64(buf, 0) == MSG_MAGIC);
	assert(get_u32(buf, 8) == MITEE_MSGQ_FASTCALL);
	assert(get_u64(buf, 12) == 0x800000000028ULL);
	assert(memcmp(buf + 40, &args, 40) == 0);
	for (i = 20; i < 40; i++)
		assert(buf[i] == 0);

	args.keys[0] = (u64)-1;
	assert(mitee_msgq_pack_call(buf, 80, &args) == 0);
	assert(get_u32(buf, 8) == MITEE_MSGQ_CALL);
	assert(memcmp(buf + 40, &args, 40) == 0);

	/* unpack_reply */
	{
		union mitee_call_args p = {};

		p.keys[0] = 0xaaaa;
		p.keys[1] = 0xbbbb;
		p.keys[2] = 0xcccc;
		p.keys[3] = 0xdddd;
		p.keys[4] = 0xeeee;

		assert(mitee_msgq_unpack_reply(NULL, 80, &type, &out_args) == -EINVAL);
		assert(mitee_msgq_unpack_reply(buf, 80, NULL, &out_args) == -EINVAL);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, NULL) == -EINVAL);
		assert(mitee_msgq_unpack_reply(buf, 39, &type, &out_args) == -EINVAL);
		assert(mitee_msgq_unpack_reply(buf, 241, &type, &out_args) == -EINVAL);

		build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 40, &p);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == 0);
		assert(type == MITEE_MSGQ_REPLY);
		assert(memcmp(&out_args, &p, 40) == 0);
		build_reply_frame(buf, 80, MITEE_MSGQ_FASTCALL_REPLY, 40, &p);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == 0);
		assert(type == MITEE_MSGQ_FASTCALL_REPLY);

		build_reply_frame(buf, 240, MITEE_MSGQ_REPLY, 40, &p);
		assert(mitee_msgq_unpack_reply(buf, 240, &type, &out_args) == 0);

		build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 40, &p);
		put_u64(buf, 0, 0xdeadbeef);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == -EPROTO);

		build_reply_frame(buf, 80, MITEE_MSGQ_CALL, 40, &p);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == -EPROTO);
		build_reply_frame(buf, 80, MITEE_MSGQ_CONTROL, 40, &p);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == -EPROTO);

		build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 39, &p);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == -EMSGSIZE);
		build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 41, &p);
		assert(mitee_msgq_unpack_reply(buf, 80, &type, &out_args) == -EMSGSIZE);
		build_reply_frame(buf, 90, MITEE_MSGQ_REPLY, 41, &p);
		assert(mitee_msgq_unpack_reply(buf, 90, &type, &out_args) == -EMSGSIZE);
		build_reply_frame(buf, 60, MITEE_MSGQ_REPLY, 40, &p);
		assert(mitee_msgq_unpack_reply(buf, 60, &type, &out_args) == -EMSGSIZE);
	}

	/* unpack_control */
	{
		assert(mitee_msgq_unpack_control(buf, 40, NULL) == -EINVAL);
		assert(mitee_msgq_unpack_control(NULL, 40, &cmd) == -EINVAL);
		assert(mitee_msgq_unpack_control(buf, 39, &cmd) == -EINVAL);
		assert(mitee_msgq_unpack_control(buf, 241, &cmd) == -EINVAL);

		build_control_req(buf, 2, 0x80000000u);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == 0);
		assert(cmd == 2);

		build_control_req(buf, 0, 0x80000000u);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == 0);
		assert(cmd == 0);

		build_control_req(buf, 1, 0x8000ffffu);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == 0);
		assert(cmd == 1);

		build_control_req(buf, 3, 0x80000000u);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == -EOPNOTSUPP);

		build_control_req(buf, 1, 0x80010000u);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == -EPROTO);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == -EPROTO);
		build_control_req(buf, 1, 0x80000000u);
		put_u32(buf, 8, 1);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == -EPROTO);
		build_control_req(buf, 1, 0x80000000u);
		put_u64(buf, 0, 0x1234);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == -EPROTO);
		build_control_req(buf, 1, 0x80000000u);
		put_u32(buf, 12, 1);
		assert(mitee_msgq_unpack_control(buf, 40, &cmd) == -EMSGSIZE);
		assert(mitee_msgq_unpack_control(buf, 41, &cmd) == -EMSGSIZE);
	}

	/* pack_control_reply */
	{
		u8 req[80];
		union mitee_call_args r = {};

		r.keys[0] = 5;
		r.keys[1] = 0x1000;
		r.keys[2] = 0x200000;
		r.keys[3] = 0x77;
		r.keys[4] = 0x88;

		assert(mitee_msgq_pack_control_reply(NULL, 80, req, 40, &r) == -EINVAL);
		build_control_req(req, 1, 0x80000000u);
		assert(mitee_msgq_pack_control_reply(out, 79, req, 40, &r) == -EINVAL);
		assert(mitee_msgq_pack_control_reply(out, 80, NULL, 40, &r) == -EINVAL);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 39, &r) == -EINVAL);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 241, &r) == -EINVAL);

		build_control_req(req, 0, 0x80000000u);
		assert(mitee_msgq_pack_control_reply(out, 40, req, 40, NULL) == 0);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 40, &r) == -EINVAL);

		build_control_req(req, 1, 0x80000000u);
		memset(out, 0xaa, sizeof(out));
		assert(mitee_msgq_pack_control_reply(out, 40, req, 40, NULL) == -EINVAL);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 40, &r) == 0);
		assert(get_u32(out, 8) == MITEE_MSGQ_FASTCALL);
		assert(get_u32(out, 12) == 40);
		assert(get_u32(out, 16) == 0x80008000u);
		assert(memcmp(out + 40, &r, 40) == 0);

		build_control_req(req, 0, 0x80000000u);
		memset(out, 0xaa, sizeof(out));
		assert(mitee_msgq_pack_control_reply(out, 40, req, 40, NULL) == 0);
		assert(get_u32(out, 8) == MITEE_MSGQ_CONTROL);
		assert(get_u32(out, 16) == 0x80008000u);
		assert(memcmp(out, req, 16) == 0);
		for (i = 40; i < 96; i++)
			assert(out[i] == 0xaa);

		build_control_req(req, 3, 0x80000000u);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 40, &r) == -EOPNOTSUPP);
		build_control_req(req, 2, 0x80000000u);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 40, &r) == -EINVAL);
		build_control_req(req, 1, 0x80010000u);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 40, &r) == -EPROTO);
		build_control_req(req, 1, 0x80000000u);
		put_u32(req, 12, 4);
		assert(mitee_msgq_pack_control_reply(out, 80, req, 40, &r) == -EMSGSIZE);
	}
}

static void test_replies(void)
{
	struct mitee_msgq_replies r;
	union mitee_call_args in = {}, got = {};
	u32 i;

	/* invalid arguments */
	assert(mitee_msgq_replies_push(NULL, MITEE_MSGQ_REPLY, &in) == -EINVAL);
	assert(mitee_msgq_replies_try_pop(NULL, MITEE_MSGQ_REPLY, &got) == -EINVAL);
	assert(mitee_msgq_replies_wait(NULL, MITEE_MSGQ_REPLY, &got) == -EINVAL);
	mitee_msgq_replies_init(&r);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, NULL) == -EINVAL);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_CALL, &in) == -EINVAL);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_FASTCALL, &in) == -EINVAL);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_CONTROL, &got) == -EINVAL);
	assert(mitee_msgq_replies_wait(&r, MITEE_MSGQ_CALL, &got) == -EINVAL);

	/* ring capacity is 31 */
	for (i = 0; i < 31; i++) {
		memset(&in, 0, sizeof(in));
		in.keys[0] = i;
		assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, &in) == 0);
	}
	memset(&in, 0, sizeof(in));
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, &in) == -ENOSPC);
	for (i = 0; i < 31; i++) {
		assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == 0);
		assert(got.keys[0] == i);
	}
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -EAGAIN);

	/* ring head/tail wrap across many pushes/pops */
	for (i = 0; i < 100; i++) {
		memset(&in, 0, sizeof(in));
		in.keys[0] = 1000 + i;
		assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, &in) == 0);
		assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == 0);
		assert(got.keys[0] == 1000 + i);
	}

	/* fast reply is a single slot */
	memset(&in, 0, sizeof(in));
	in.keys[0] = 0xf00d;
	in.keys[1] = 0xbeef;
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_FASTCALL_REPLY, &in) == 0);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_FASTCALL_REPLY, &in) == -ENOSPC);
	/* an event reply can still be queued while fast is full */
	memset(&in, 0, sizeof(in));
	in.keys[0] = 77;
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, &in) == 0);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_FASTCALL_REPLY, &got) == 0);
	assert(got.keys[0] == 0xf00d && got.keys[1] == 0xbeef);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_FASTCALL_REPLY, &got) == -EAGAIN);
	assert(r.fast_valid == false && r.fast.keys[0] == 0);

	/* wait returns an already queued event */
	assert(mitee_msgq_replies_wait(&r, MITEE_MSGQ_REPLY, &got) == 0);
	assert(got.keys[0] == 77);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -EAGAIN);

	/* wait returns an already queued fast reply */
	memset(&in, 0, sizeof(in));
	in.keys[2] = 0x12345678;
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_FASTCALL_REPLY, &in) == 0);
	assert(mitee_msgq_replies_wait(&r, MITEE_MSGQ_FASTCALL_REPLY, &got) == 0);
	assert(got.keys[2] == 0x12345678);

	/* stop: error propagation and default ESHUTDOWN */
	mitee_msgq_replies_init(&r);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, &in) == 0);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_FASTCALL_REPLY, &in) == 0);
	mitee_msgq_replies_stop(&r, -EIO);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -EIO);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_FASTCALL_REPLY, &got) == -EIO);
	assert(mitee_msgq_replies_wait(&r, MITEE_MSGQ_REPLY, &got) == -EIO);
	assert(mitee_msgq_replies_push(&r, MITEE_MSGQ_REPLY, &in) == -EIO);
	assert(r.head == 0 && r.tail == 0 && r.fast_valid == false);
	/* a second stop must not overwrite the first error */
	mitee_msgq_replies_stop(&r, -EINVAL);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -EIO);

	mitee_msgq_replies_init(&r);
	mitee_msgq_replies_stop(&r, -EAGAIN);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -ESHUTDOWN);
	mitee_msgq_replies_init(&r);
	mitee_msgq_replies_stop(&r, 0);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -ESHUTDOWN);
	mitee_msgq_replies_init(&r);
	mitee_msgq_replies_stop(&r, -EIO);
	assert(mitee_msgq_replies_try_pop(&r, MITEE_MSGQ_REPLY, &got) == -EIO);
}

static void init_transport(struct mitee_msgq_transport *tr, u64 base, u64 size)
{
	memset(tr, 0, sizeof(*tr));
	assert(mitee_msgq_transport_init(tr, (void *)(uintptr_t)0x1000,
					 base, size) == 0);
}

static void test_transport(void)
{
	struct mitee_msgq_transport tr;
	union mitee_call_args args = {};
	union mitee_call_args got = {};
	u8 buf[256] = {};
	u64 pa = 0, size = 0;
	u32 type;

	/* init validation */
	assert(mitee_msgq_transport_init(NULL, (void *)0x1000, 0x200000000ULL,
					 0x200000) == -EINVAL);
	memset(&tr, 0, sizeof(tr));
	assert(mitee_msgq_transport_init(&tr, NULL, 0x200000000ULL, 0x200000) == -EINVAL);
	assert(mitee_msgq_transport_init(&tr, (void *)(uintptr_t)0xfffffffffffff001ULL,
					 0x200000000ULL, 0x200000) == -EINVAL);
	assert(mitee_msgq_transport_init(&tr, (void *)0x1000, 0x200000000ULL,
					 0x1fffff) == -EINVAL);
	assert(mitee_msgq_transport_init(&tr, (void *)0x1000,
					 0xffffffffffff0000ULL, 0x200000) == -EINVAL);
	assert(mitee_msgq_transport_init(&tr, (void *)(uintptr_t)0xfffffffffffff000ULL,
					 0x200000000ULL, 0x200000) == 0);

	/* set_state transitions */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	assert(mitee_msgq_transport_set_state(NULL, 1) == -EINVAL);
	assert(mitee_msgq_transport_set_state(&tr, 0) == -EINVAL);
	assert(mitee_msgq_transport_set_state(&tr, 4) == -EINVAL);
	assert(mitee_msgq_transport_set_state(&tr, 1) == 0);
	assert(mitee_msgq_transport_set_state(&tr, 1) == 0);
	assert(mitee_msgq_transport_set_state(&tr, 2) == 0);
	assert(mitee_msgq_transport_set_state(&tr, 1) == -EINVAL);
	assert(mitee_msgq_transport_set_state(&tr, 3) == 0);
	assert(mitee_msgq_transport_set_state(&tr, 2) == -EINVAL);
	assert(tr.vm_state == 3);

	reset_msgq_hooks();
	mitee_msgq_transport_stop(&tr, -EIO);
	assert(tr.closed == true);
	assert(tr.vm_state == 0);
	assert(cancel_calls == 2);
	assert(mitee_msgq_transport_set_state(&tr, 3) == -ESHUTDOWN);
	assert(mitee_msgq_replies_try_pop(&tr.replies, MITEE_MSGQ_REPLY, &got) == -EIO);

	/* receive path */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	memset(&args, 0, sizeof(args));
	args.keys[0] = 0x1111;
	args.keys[4] = 0x5555;
	build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 40, &args);
	assert(mitee_msgq_transport_receive(NULL, buf, 80) == -EINVAL);
	assert(mitee_msgq_transport_receive(&tr, buf, 80) == -EAGAIN);
	assert(mitee_msgq_transport_set_state(&tr, 2) == 0);
	assert(mitee_msgq_transport_receive(&tr, buf, 80) == 0);
	memset(&got, 0, sizeof(got));
	assert(mitee_msgq_replies_try_pop(&tr.replies, MITEE_MSGQ_REPLY, &got) == 0);
	assert(memcmp(&got, &args, 40) == 0);
	build_reply_frame(buf, 80, MITEE_MSGQ_FASTCALL_REPLY, 40, &args);
	assert(mitee_msgq_transport_receive(&tr, buf, 80) == 0);
	memset(&got, 0, sizeof(got));
	assert(mitee_msgq_replies_try_pop(&tr.replies, MITEE_MSGQ_FASTCALL_REPLY,
					  &got) == 0);
	assert(memcmp(&got, &args, 40) == 0);
	build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 40, &args);
	put_u64(buf, 0, 0xbad);
	assert(mitee_msgq_transport_receive(&tr, buf, 80) == -EPROTO);
	mitee_msgq_transport_stop(&tr, -EIO);
	assert(mitee_msgq_transport_receive(&tr, buf, 80) == -ESHUTDOWN);

	/* stop_locked */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	assert(mitee_msgq_transport_set_state(&tr, 2) == 0);
	reset_msgq_hooks();
	mitee_msgq_transport_stop_locked(&tr, -EIO);
	assert(tr.closed == true && tr.vm_state == 0);
	assert(cancel_calls == 1);
	assert(mitee_msgq_replies_try_pop(&tr.replies, MITEE_MSGQ_REPLY, &got) == -EIO);

	/* send_control */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	reset_msgq_hooks();
	memset(buf, 0x5a, sizeof(buf));
	assert(mitee_msgq_transport_send_control(NULL, buf, 40) == -EINVAL);
	assert(mitee_msgq_transport_send_control(&tr, NULL, 40) == -EINVAL);
	assert(mitee_msgq_transport_send_control(&tr, buf, 39) == -EINVAL);
	assert(mitee_msgq_transport_send_control(&tr, buf, 41) == -EINVAL);
	assert(mitee_msgq_transport_send_control(&tr, buf, 79) == -EINVAL);
	assert(mitee_msgq_transport_send_control(&tr, buf, 81) == -EINVAL);
	assert(send_calls == 0);
	assert(mitee_msgq_transport_send_control(&tr, buf, 40) == 0);
	assert(send_calls == 1 && sent_len == 40 && sent_flags == 0);
	assert(memcmp(sent_buf, buf, 40) == 0);
	assert(mitee_msgq_transport_send_control(&tr, buf, 80) == 0);
	assert(send_calls == 2 && sent_len == 80);
	assert(tr.closed == false);

	/* send_control failure tears the transport down */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	assert(mitee_msgq_transport_set_state(&tr, 2) == 0);
	reset_msgq_hooks();
	send_ret = -EIO;
	assert(mitee_msgq_transport_send_control(&tr, buf, 40) == -EIO);
	assert(send_calls == 1 && cancel_calls == 1);
	assert(tr.closed == true && tr.vm_state == 0);
	assert(mitee_msgq_replies_try_pop(&tr.replies, MITEE_MSGQ_REPLY, &got) == -EIO);
	assert(mitee_msgq_transport_send_control(&tr, buf, 40) == -ESHUTDOWN);
	assert(send_calls == 1);

	/* freeze_queue geometry checks */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	reset_msgq_hooks();
	assert(mitee_msgq_transport_freeze_queue(NULL, &pa, &size) == -EINVAL);
	assert(mitee_msgq_transport_freeze_queue(&tr, NULL, &size) == -EINVAL);
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, NULL) == -EINVAL);
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == -EINVAL);

	tr.queue_pa = 0;
	tr.queue_size = 12288;
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == -EINVAL);
	tr.queue_pa = 0x300000000ULL;
	tr.queue_size = 4096;
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == -EINVAL);
	tr.queue_pa = 0xffffffffffffe000ULL;
	tr.queue_size = 12288;
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == -EINVAL);
	assert(tr.queue_frozen == false);

	tr.queue_pa = 0x300000000ULL;
	tr.queue_size = 12288;
	pa = 0;
	size = 0;
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == 0);
	assert(pa == 0x300000000ULL && size == 12288);
	assert(tr.queue_frozen == true);
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == 0);

	/* freeze is refused once the transport is closed */
	mitee_msgq_transport_stop(&tr, -ESHUTDOWN);
	assert(mitee_msgq_transport_freeze_queue(&tr, &pa, &size) == -ESHUTDOWN);

	/* a fresh transport is needed for the receive-shutdown check */
	init_transport(&tr, 0x200000000ULL, 0x400000);
	mitee_msgq_transport_stop(&tr, -EIO);

	/* transport_receive also reports ESHUTDOWN on a stopped transport */
	build_reply_frame(buf, 80, MITEE_MSGQ_REPLY, 40, &args);
	assert(mitee_msgq_transport_receive(&tr, buf, 80) == -ESHUTDOWN);
	(void)type;
}

int main(void)
{
	u32 type, cmd;
	struct shm_mem_msg msg = {};
	struct shm_mem_desc desc = {};
	struct shm_mem_msg ringbuf[16] = {};
	struct mitee_msg_ringbuf ring = { .desc = &desc, .buf = ringbuf };
	u8 src_raw[32 + 64] = {};
	u8 dst_raw[32 + 64] = {};
	struct optee_msg_arg *src = (struct optee_msg_arg *)src_raw;
	struct optee_msg_arg *dst = (struct optee_msg_arg *)dst_raw;

	(void)type; (void)cmd;
	test_smc_notify();
	test_msgq_pack_unpack();
	test_replies();
	test_transport();

	/* shm pack/unpack + ring */
	src->cmd = 1; src->func = 2; src->session = 3; src->num_params = 2;
	memset(src->params, 0x5a, 64);
	assert(mitee_shm_pack(&msg, 0x11, 1, src, sizeof(msg)) == 0);
	assert(mitee_shm_unpack(&msg, &type, &cmd, dst, sizeof(dst_raw)) == 0);
	assert(type == 0x11 && cmd == 1);
	assert(dst->cmd == src->cmd && dst->num_params == 2);
	assert(memcmp(dst->params, src->params, 64) == 0);
	desc.size = 16;
	desc.head = 0; desc.tail = 0;
	msg.magic = 0x1234;
	assert(mitee_shm_enqueue(&ring, &msg) == 0);
	assert(desc.head == 1 && desc.tail == 0);
	{
		struct shm_mem_msg gotmsg = {};

		assert(mitee_shm_dequeue(&ring, &gotmsg) == 0);
		assert(gotmsg.magic == 0x1234);
		assert(desc.tail == 1);
		assert(mitee_shm_dequeue(&ring, &gotmsg) == -ENODATA);
	}
	printf("host protocol tests: ALL PASS\n");
	return 0;
}
