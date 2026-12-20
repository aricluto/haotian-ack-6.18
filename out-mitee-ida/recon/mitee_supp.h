/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_SUPP_H
#define _MITEE_SUPP_H
#include <linux/completion.h>
#include <linux/idr.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/tee_core.h>

struct mitee_tee;
struct tee_context;
struct tee_param;
struct tee_shm;

struct mitee_supp {
	struct mutex lock;
	struct mutex recv_lock;
	void *core_fops;
	struct tee_shm *recv_shm[6];
	u32 recv_count;
	bool suspended;
	struct tee_context *ctx;
	struct list_head notifier;
	struct idr ids;
	wait_queue_head_t wait;
	int sync_id;
	int next_id;
	u32 queued;
	bool closed;
};

struct mitee_supp_request {
	struct list_head link;
	struct completion done;
	struct tee_param *params;
	u32 count;
	u32 func;
	u32 ret;
	int id;
	bool queued;
	bool shm_alloc;
	struct tee_shm *allocated_shm;
};

void mitee_supp_init(struct mitee_supp *supp);
int mitee_supp_device_init(struct mitee_tee *tee);
int mitee_supp_open(struct tee_context *ctx);
void mitee_supp_release(struct tee_context *ctx);
void mitee_supp_abort_locked(struct mitee_supp *supp);
void mitee_supp_cancel(struct mitee_supp *supp);
u32 mitee_supp_request(struct mitee_supp *supp, u32 func, u32 count,
		       struct tee_param *params);
u32 mitee_supp_request_inner(struct mitee_supp *supp, u32 func, u32 count,
			     struct tee_param *params,
			     struct tee_shm **allocated_shm,
			     struct tee_context *expected_ctx);
struct tee_shm *mitee_supp_shm_alloc(struct mitee_tee *tee, size_t size);
u32 mitee_supp_shm_free(struct mitee_tee *tee, struct tee_shm *shm);

int mitee_supp_recv(struct tee_context *ctx, u32 *func, u32 *count,
		    struct tee_param *params);
int mitee_supp_send(struct tee_context *ctx, u32 ret, u32 count,
		    struct tee_param *params);

extern const struct tee_desc mitee_supp_desc;

#endif
