#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <linux/errno.h>
#include "mitee_yield.h"
#include "mitee_shm.h"
#include "mitee_shm.h"

static int cancel_calls, quiesce_calls, exchange_calls, owner_ret;
static u32 saved_id;
static int quit_owner(struct mitee_msgq_owner *o) { (void)o; quiesce_calls++; return 0; }
int mitee_msgq_owner_quiesce(struct mitee_msgq_owner *o) { return quit_owner(o); }
int mitee_msgq_owner_call(struct mitee_msgq_owner *o, union mitee_call_args *a) { (void)o; (void)a; exchange_calls++; return owner_ret; }
int mitee_shm_pack(struct shm_mem_msg *d, u32 a2, u32 a3, const struct optee_msg_arg *s, size_t l) { (void)d; (void)a3; (void)s; (void)l; saved_id = a2; return 0; }
int mitee_shm_enqueue(struct mitee_msg_ringbuf *r, const struct shm_mem_msg *m) { (void)r; (void)m; return 0; }
int mitee_shm_dequeue(struct mitee_msg_ringbuf *r, struct shm_mem_msg *m) { (void)r; (void)m; return 0; }
int mitee_shm_unpack(const struct shm_mem_msg *m, u32 *a2, u32 *a3, struct optee_msg_arg *d, size_t l) { (void)m; (void)l; *a2 = saved_id; *a3 = 0x80000001; d->num_params = 0; return 0; }
static int op_call(void *d, struct optee_msg_arg *a, size_t l) { (void)d; (void)a; (void)l; return 0; }
static void op_cancel(void *d) { (void)d; cancel_calls++; }
static const struct mitee_yield_ops ops = { .call = op_call, .cancel_rpc = op_cancel };

int main(void)
{
	struct mitee_msgq_owner owner = {};
	struct mitee_yield y = {};
	u32 arg[8] = {};

	assert(mitee_yield_init(&y, &owner, &ops, NULL) == -EINVAL);
	owner.initialized = true;
	assert(mitee_yield_init(&y, &owner, &ops, (void *)0x1234) == 0);
	assert(mitee_yield_call(&y, arg, sizeof(arg)) == -EAGAIN);
	owner.queue_owned = true;
	owner.transport_ready = true;
	owner.transport.vm_state = 3;
	arg[7] = 0;
	assert(mitee_yield_call(&y, arg, 32) == 0);
	assert(y.next_id == 1 && exchange_calls == 1 && y.active == 0);
	assert(mitee_yield_call(&y, arg, 32) == 0);
	assert(y.next_id == 2 && exchange_calls == 2);
	owner_ret = -EIO;
	assert(mitee_yield_call(&y, arg, 32) == -EIO);
	assert(y.closed == true);
	assert(mitee_yield_stop(&y) == 0);
	assert(cancel_calls == 1 && quiesce_calls == 2);
	/* invalid args/capacity */
	assert(mitee_yield_call(&y, arg, 31) == -EINVAL);
	arg[7] = 7;
	assert(mitee_yield_call(&y, arg, 256) == -EINVAL);
	/* closed admission rejects */
	op_cancel(NULL);
	printf("host yield tests: ALL PASS\n");
	return 0;
}
