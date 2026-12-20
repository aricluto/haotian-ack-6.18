#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/idr.h>
#include <linux/list.h>
#include <linux/slab.h>
#include "mitee_tasks.h"
#include "mitee_yield.h"
#include "mitee_shm.h"
#include "mitee_shm.h"

/* ---- fake kthread layer ---- */
#define MAX_FAKE_TASKS 32

static struct task_struct fake_tasks[MAX_FAKE_TASKS];
static int fake_create_count;
static int fake_create_fail_at = -1;
static int fake_bound_calls;
static void *fake_bound_mask;
static int fake_wake_calls;
static int fake_stop_calls;
static int should_stop_flag;
static struct task_struct *last_worker;

static void reset_kthread(void)
{
	memset(fake_tasks, 0, sizeof(fake_tasks));
	fake_create_count = 0;
	fake_create_fail_at = -1;
	fake_bound_calls = 0;
	fake_bound_mask = NULL;
	fake_wake_calls = 0;
	fake_stop_calls = 0;
	should_stop_flag = 0;
	last_worker = NULL;
}

struct task_struct *kthread_create_on_node(int (*threadfn)(void *data),
					   void *data, int node,
					   const char namefmt[], ...)
{
	struct task_struct *t;
	va_list ap;
	int idx;

	va_start(ap, namefmt);
	idx = va_arg(ap, int);
	va_end(ap);
	if (fake_create_fail_at >= 0 &&
	    fake_create_count == fake_create_fail_at) {
		fake_create_count++;
		return ERR_PTR(-ENOMEM);
	}
	assert(fake_create_count < MAX_FAKE_TASKS);
	t = &fake_tasks[fake_create_count++];
	memset(t, 0, sizeof(*t));
	t->host_threadfn = threadfn;
	t->host_data = data;
	t->host_index = idx;
	t->host_node = node;
	last_worker = t;
	return t;
}

void kthread_bind_mask(struct task_struct *k, const void *mask)
{
	k->host_affinity = (void *)mask;
	fake_bound_calls++;
	fake_bound_mask = (void *)mask;
}

int wake_up_process(struct task_struct *k)
{
	k->host_wakes++;
	fake_wake_calls++;
	return 0;
}

bool kthread_should_stop(void)
{
	return should_stop_flag != 0;
}

int kthread_stop_put(struct task_struct *k)
{
	k->host_stopped++;
	fake_stop_calls++;
	return 0;
}

/* ---- simulation of msgq/shm/rpc callbacks ---- */
static int cancel_calls, quiesce_calls, quiesce_ret;
static int pack_calls, pack_fail, reply_packs;
static u32 request_id, request_num_params, reply_id, reply_type;
static void *request_arg;
static size_t request_len;
static int enqueue_calls, enqueue_fail_count;
static int dequeue_calls, unpack_calls;
static int owner_call_calls, owner_call_fail, owner_call_fast_first;
static int saw_cmd2;
static int unpack_mode;
static u32 response_id_override, callback_id;
static int op_call_ret, op_call_saw_ret_origin, callback_calls;
static void *op_data_seen;
static size_t op_len_seen;
static int auto_worker;
static struct task_struct *auto_worker_task;
static struct mitee_tasks *drain_tasks;
static int alloc_should_fail;

int hosttest_alloc_fail(void)
{
	return alloc_should_fail;
}

void hosttest_schedule_hook(void)
{
	if (drain_tasks) {
		drain_tasks->active = 0;
		drain_tasks = NULL;
	}
}

void hosttest_wait_for_completion(struct completion *c)
{
	if (!auto_worker)
		return;
	auto_worker = 0;
	assert(auto_worker_task && auto_worker_task->host_threadfn);
	auto_worker_task->host_threadfn(auto_worker_task->host_data);
	assert(c->done == 1);
}

int mitee_msgq_owner_quiesce(struct mitee_msgq_owner *o)
{
	(void)o;
	quiesce_calls++;
	return quiesce_ret;
}

int mitee_msgq_owner_call(struct mitee_msgq_owner *o,
			  union mitee_call_args *args)
{
	(void)o;
	owner_call_calls++;
	if (owner_call_fail)
		return owner_call_fail;
	if (owner_call_fast_first && owner_call_calls == 1) {
		owner_call_fast_first = 0;
		args->keys[0] = 2;
		return 0;
	}
	if (args->keys[0] == 0x80000002ULL)
		saw_cmd2 = 1;
	return 0;
}

int mitee_shm_pack(struct shm_mem_msg *dest, u32 a2, u32 a3,
		   const struct optee_msg_arg *src, size_t len)
{
	assert(dest && src);
	if (a3 == 1) {
		pack_calls++;
		if (pack_fail)
			return pack_fail;
		request_id = a2;
		request_num_params = src->num_params;
		request_arg = (void *)src;
		request_len = len;
	} else if (a3 == 2) {
		reply_packs++;
		reply_id = a2;
		reply_type = a3;
	}
	return 0;
}

int mitee_shm_enqueue(struct mitee_msg_ringbuf *ring,
		      const struct shm_mem_msg *msg)
{
	(void)ring;
	(void)msg;
	enqueue_calls++;
	if (enqueue_fail_count > 0) {
		enqueue_fail_count--;
		return -EAGAIN;
	}
	return 0;
}

int mitee_shm_dequeue(struct mitee_msg_ringbuf *ring,
		      struct shm_mem_msg *msg)
{
	(void)ring;
	(void)msg;
	dequeue_calls++;
	return 0;
}

int mitee_shm_unpack(const struct shm_mem_msg *msg, u32 *a2, u32 *a3,
		     struct optee_msg_arg *dest, size_t len)
{
	(void)msg;
	unpack_calls++;
	assert(a2 && a3 && dest && len == 224);
	memset(dest, 0, len);
	if (unpack_mode == 1 && unpack_calls == 1) {
		*a2 = callback_id;
		*a3 = 0x80000002;
		dest->num_params = 0;
		return 0;
	}
	if (unpack_mode == 2) {
		*a2 = 0;
		*a3 = 0x12345678;
		return 0;
	}
	*a2 = response_id_override ? response_id_override : request_id;
	*a3 = 0x80000001;
	dest->cmd = 0x41424344;
	dest->num_params = request_num_params;
	should_stop_flag = 1;
	return 0;
}

static int op_call(void *d, struct optee_msg_arg *a, size_t l)
{
	callback_calls++;
	op_data_seen = d;
	op_len_seen = l;
	op_call_saw_ret_origin =
		((struct optee_msg_arg *)a)->ret_origin;
	return op_call_ret;
}

static void op_cancel(void *d)
{
	(void)d;
	cancel_calls++;
}

static const struct mitee_yield_ops ops = {
	.call = op_call,
	.cancel_rpc = op_cancel,
};

static void reset_sim(void)
{
	cancel_calls = 0;
	quiesce_calls = 0;
	quiesce_ret = 0;
	pack_calls = 0;
	pack_fail = 0;
	reply_packs = 0;
	request_id = 0;
	request_num_params = 0;
	reply_id = 0;
	reply_type = 0;
	request_arg = NULL;
	request_len = 0;
	enqueue_calls = 0;
	enqueue_fail_count = 0;
	dequeue_calls = 0;
	unpack_calls = 0;
	owner_call_calls = 0;
	owner_call_fail = 0;
	owner_call_fast_first = 0;
	saw_cmd2 = 0;
	unpack_mode = 0;
	response_id_override = 0;
	callback_id = 0;
	op_call_ret = 0;
	op_call_saw_ret_origin = 0;
	callback_calls = 0;
	op_data_seen = NULL;
	op_len_seen = 0;
	auto_worker = 0;
	auto_worker_task = NULL;
	drain_tasks = NULL;
	alloc_should_fail = 0;
}

static void setup_owner(struct mitee_msgq_owner *owner)
{
	memset(owner, 0, sizeof(*owner));
	owner->initialized = true;
	owner->queue_owned = true;
	owner->transport_ready = true;
	owner->transport.vm_state = 3;
}

static void start_one(struct mitee_tasks *t, struct mitee_msgq_owner *owner)
{
	setup_owner(owner);
	reset_kthread();
	assert(mitee_tasks_init(t, owner, &ops, (void *)0x77) == 0);
	assert(mitee_tasks_start(t, 1) == 0);
	assert(last_worker != NULL);
	auto_worker_task = last_worker;
}

int main(void)
{
	struct mitee_msgq_owner owner = {};
	struct mitee_tasks t = {};
	struct mitee_tasks t2 = {};
	u8 argbuf[224] __attribute__((aligned(8)));
	struct optee_msg_arg *arg = (struct optee_msg_arg *)argbuf;

	/* init / abort / stop_locked */
	reset_sim();
	reset_kthread();
	assert(mitee_tasks_stop(NULL) == -EINVAL);
	assert(mitee_tasks_init(&t, &owner, &ops, NULL) == -EINVAL);
	owner.initialized = true;
	assert(mitee_tasks_init(&t, &owner, &ops, (void *)0x1) == 0);
	assert(t.ids_live == true && t.closed == false);
	mitee_tasks_abort(&t, 0);
	assert(t.closed == true && t.error == -ESHUTDOWN);
	assert(cancel_calls == 1 && quiesce_calls == 1);
	/* stop_locked on already closed tasks calls cancel/quiesce again */
	assert(mitee_tasks_stop_locked(&t) == 0);
	assert(cancel_calls == 2 && quiesce_calls == 2);
	assert(t.ids_live == false);
	mitee_tasks_abort(&t, -5);
	assert(t.error == -ESHUTDOWN);

	/* start_affinity: validation and success with affinity */
	reset_sim();
	reset_kthread();
	setup_owner(&owner);
	assert(mitee_tasks_init(&t, &owner, &ops, (void *)0x77) == 0);
	assert(mitee_tasks_start_affinity(NULL, 1, NULL) == -EINVAL);
	assert(mitee_tasks_start_affinity(&t, 0, NULL) == -EINVAL);
	assert(mitee_tasks_start_affinity(&t, 16, NULL) == -EINVAL);
	assert(fake_create_count == 0 && t.workers == NULL && !t.started);
	assert(mitee_tasks_start_affinity(&t, 2, (void *)0x1234) == 0);
	assert(t.started && t.worker_count == 2 && t.workers != NULL);
	assert(t.workers[0]->host_index == 0 && t.workers[1]->host_index == 1);
	assert(t.workers[0]->host_node == NUMA_NO_NODE);
	assert(t.workers[1]->host_node == NUMA_NO_NODE);
	assert(t.workers[0]->host_affinity == (void *)0x1234);
	assert(t.workers[1]->host_affinity == (void *)0x1234);
	assert(fake_bound_calls == 2 && fake_bound_mask == (void *)0x1234);
	assert(fake_wake_calls == 2);
	assert(t.workers[0]->host_wakes == 1 && t.workers[1]->host_wakes == 1);
	assert(mitee_tasks_start(&t, 1) == -EBUSY);
	assert(mitee_tasks_stop(&t) == 0);
	assert(fake_stop_calls == 2 && t.workers == NULL && t.worker_count == 0);
	assert(!t.started && !t.ids_live && t.closed);

	/* start_affinity: worker creation failure tears everything down */
	reset_sim();
	reset_kthread();
	setup_owner(&owner);
	assert(mitee_tasks_init(&t, &owner, &ops, (void *)0x77) == 0);
	fake_create_fail_at = 1;
	assert(mitee_tasks_start_affinity(&t, 3, NULL) == -ENOMEM);
	assert(fake_create_count == 2);
	assert(fake_stop_calls == 1);
	assert(t.workers == NULL && t.worker_count == 0 && !t.started);
	assert(t.closed && t.error == -ESHUTDOWN && !t.ids_live);
	assert(cancel_calls == 2 && quiesce_calls == 2);

	/* start_affinity: rejected once closed */
	reset_sim();
	reset_kthread();
	setup_owner(&owner);
	assert(mitee_tasks_init(&t, &owner, &ops, (void *)0x77) == 0);
	mitee_tasks_abort(&t, -EIO);
	reset_sim();
	assert(mitee_tasks_start_affinity(&t, 1, NULL) == -ESHUTDOWN);
	assert(fake_create_count == 0);
	assert(mitee_tasks_stop(&t) == 0);

	/* start_affinity: worker array allocation failure */
	reset_sim();
	reset_kthread();
	setup_owner(&owner);
	assert(mitee_tasks_init(&t, &owner, &ops, (void *)0x77) == 0);
	alloc_should_fail = 1;
	assert(mitee_tasks_start_affinity(&t, 2, NULL) == -ENOMEM);
	alloc_should_fail = 0;
	assert(t.workers == NULL && t.worker_count == 0 && !t.started);
	assert(!t.closed && fake_create_count == 0);
	assert(mitee_tasks_stop_locked(&t) == 0);
	assert(!t.ids_live);

	/* call: argument validation, gating and closed error */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	arg->num_params = 0;
	assert(mitee_tasks_call(NULL, arg, 32) == -EINVAL);
	assert(mitee_tasks_call(&t, NULL, 32) == -EINVAL);
	assert(mitee_tasks_call(&t, arg, 31) == -EINVAL);
	arg->num_params = 7;
	assert(mitee_tasks_call(&t, arg, 1024) == -EINVAL);
	arg->num_params = 2;
	assert(mitee_tasks_call(&t, arg, 95) == -EINVAL);
	arg->num_params = 0;
	owner.queue_owned = false;
	assert(mitee_tasks_call(&t, arg, 32) == -EAGAIN);
	owner.queue_owned = true;
	owner.transport_ready = false;
	assert(mitee_tasks_call(&t, arg, 32) == -EAGAIN);
	owner.transport_ready = true;
	owner.transport.vm_state = 2;
	assert(mitee_tasks_call(&t, arg, 32) == -EAGAIN);
	owner.transport.vm_state = 3;
	t.active = 15;
	assert(mitee_tasks_call(&t, arg, 32) == -EBUSY);
	assert(t.active == 15);
	t.active = 0;
	setup_owner(&owner);
	reset_kthread();
	setup_owner(&owner);
	assert(mitee_tasks_init(&t2, &owner, &ops, (void *)0x77) == 0);
	assert(mitee_tasks_call(&t2, arg, 32) == -EAGAIN);
	assert(mitee_tasks_stop_locked(&t2) == 0);
	mitee_tasks_abort(&t, -EIO);
	assert(mitee_tasks_call(&t, arg, 32) == -EIO);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: successful round trip through worker */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	arg->num_params = 1;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 64) == 0);
	assert(pack_calls == 1 && request_id == 1 && request_num_params == 1);
	assert(request_arg == arg && request_len == 64);
	assert(enqueue_calls == 1 && owner_call_calls == 1);
	assert(dequeue_calls == 1 && unpack_calls == 1);
	assert(arg->cmd == 0x41424344 && arg->num_params == 1);
	assert(t.queued == 0 && t.active == 0 && !t.closed);
	assert(idr_find(&t.ids, 1) == NULL);
	assert(callback_calls == 0 && reply_packs == 0);
	assert(should_stop_flag == 1);
	assert(mitee_tasks_stop(&t) == 0);
	assert(fake_stop_calls == 1);

	/* call: pack failure aborts queued task */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	pack_fail = -EINVAL;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 32) == -EINVAL);
	assert(t.closed && t.error == -EINVAL);
	assert(list_empty(&t.pending) && t.queued == 0 && t.active == 0);
	assert(idr_find(&t.ids, 1) == NULL);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: enqueue -EAGAIN retries the pending task */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	enqueue_fail_count = 1;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 32) == 0);
	assert(pack_calls == 2 && enqueue_calls == 2);
	assert(t.queued == 0 && t.active == 0 && !t.closed);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: msgq_owner_call failure aborts */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	owner_call_fail = -EIO;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 32) == -EIO);
	assert(t.closed && t.error == -EIO && t.active == 0);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: response with unknown id is -EPROTO */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	response_id_override = 4242;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 32) == -EPROTO);
	assert(t.closed && t.error == -EPROTO && t.active == 0);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: unexpected response type is -EPROTO */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	unpack_mode = 2;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 32) == -EPROTO);
	assert(t.closed && t.error == -EPROTO && t.active == 0);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: callback message path plus fast-reply command transition */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	arg->num_params = 1;
	unpack_mode = 1;
	callback_id = 7;
	owner_call_fast_first = 1;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 64) == 0);
	assert(callback_calls == 1);
	assert(op_data_seen == (void *)0x77 && op_len_seen == 224);
	assert(op_call_saw_ret_origin == 2);
	assert(saw_cmd2 == 1);
	assert(reply_packs == 1 && reply_id == 7 && reply_type == 2);
	assert(enqueue_calls == 2 && pack_calls == 1);
	assert(owner_call_calls == 3);
	assert(unpack_calls == 2 && dequeue_calls == 2);
	assert(arg->cmd == 0x41424344);
	assert(!t.closed && t.active == 0 && t.queued == 0);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: callback failure aborts */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	unpack_mode = 1;
	callback_id = 9;
	op_call_ret = -EIO;
	auto_worker = 1;
	assert(mitee_tasks_call(&t, arg, 32) == -EIO);
	assert(callback_calls == 1);
	assert(t.closed && t.error == -EIO && t.active == 0);
	assert(mitee_tasks_stop(&t) == 0);

	/* call: task allocation failure */
	reset_sim();
	start_one(&t, &owner);
	memset(argbuf, 0, sizeof(argbuf));
	alloc_should_fail = 1;
	assert(mitee_tasks_call(&t, arg, 32) == -ENOMEM);
	alloc_should_fail = 0;
	assert(t.active == 0 && t.queued == 0 && !t.closed);
	assert(mitee_tasks_stop(&t) == 0);

	/* worker returns 0 when stopped while idle */
	reset_sim();
	start_one(&t, &owner);
	should_stop_flag = 1;
	assert(auto_worker_task->host_threadfn(auto_worker_task->host_data) == 0);
	assert(!t.closed);
	assert(mitee_tasks_stop(&t) == 0);

	/* abort completes queued task and unlinks it */
	reset_sim();
	reset_kthread();
	setup_owner(&owner);
	assert(mitee_tasks_init(&t, &owner, &ops, (void *)0x77) == 0);
	{
		struct mitee_task *pt = kzalloc(sizeof(*pt), GFP_KERNEL);

		assert(pt != NULL);
		INIT_LIST_HEAD(&pt->link);
		init_completion(&pt->done);
		pt->capacity = 64;
		pt->type = 0;
		pt->state = MITEE_TASK_QUEUED;
		pt->id = idr_alloc(&t.ids, pt, 1, 0x7fffffff, GFP_KERNEL);
		assert(pt->id == 1);
		list_add_tail(&pt->link, &t.pending);
		t.queued = 1;
		mitee_tasks_abort(&t, -EIO);
		assert(pt->state == MITEE_TASK_DONE && pt->error == -EIO);
		assert(pt->done.done == 1);
		assert(list_empty(&t.pending) && t.queued == 0);
		assert(t.closed && t.error == -EIO);
		assert(idr_find(&t.ids, 1) == pt);
		assert(mitee_tasks_stop_locked(&t) == 0);
		assert(!t.ids_live);
		kfree(pt);
	}

	/* stop drains active callers and propagates quiesce error */
	reset_sim();
	start_one(&t, &owner);
	t.active = 1;
	drain_tasks = &t;
	assert(mitee_tasks_stop(&t) == 0);
	assert(t.active == 0 && drain_tasks == NULL);
	assert(t.workers == NULL && !t.started && !t.ids_live && t.closed);

	reset_sim();
	start_one(&t, &owner);
	quiesce_ret = -EIO;
	assert(mitee_tasks_stop(&t) == -EIO);
	quiesce_ret = 0;

	printf("host tasks tests: ALL PASS\n");
	return 0;
}
