#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include "mitee_rpc.h"
#include "mitee_tee.h"

struct tee_shm *mitee_supp_shm_alloc(struct mitee_tee *t, size_t s) { (void)t; (void)s; return NULL; }
u32 mitee_supp_shm_free(struct mitee_tee *t, struct tee_shm *s) { (void)t; (void)s; return 0; }
int mitee_memory_rpc_add(struct mitee_shm_registry *r, struct tee_shm *s, u32 t) { (void)r; (void)s; (void)t; return 0; }
struct tee_shm *mitee_memory_rpc_take(struct mitee_shm_registry *r, u64 id, u32 t) { (void)r; (void)id; (void)t; return NULL; }
static u32 cb1(void *a, void *b, u32 c, void *d) { (void)a; (void)b; (void)c; (void)d; return 1; }
static u32 cb2(void *a, void *b, u32 c, void *d) { (void)a; (void)b; (void)c; (void)d; return 2; }
static u32 cbctx(void *a, struct optee_msg_param_value *b, void *c, u32 d, void *e) { (void)a; (void)b; (void)c; (void)d; (void)e; return 3; }
static int mapfn(void *d, u64 a, u64 b, u64 c, u64 e, struct mitee_rpc_span *s) { (void)d;(void)a;(void)b;(void)c;(void)e;(void)s; return 0; }
static void relfn(void *d, struct mitee_rpc_span *s) { (void)d;(void)s; }
int main(void)
{
	struct mitee_rpc_dispatch rpc = {};
	struct mitee_rpc_buffer_ops bad = { .map = mapfn };
	struct mitee_rpc_buffer_ops ops = { .map = mapfn, .release = relfn };
	struct mitee_rpc_wait_entry *e1, *e2;
	int data = 0;

	assert(mitee_rpc_dispatch_init(&rpc, &bad, &data) == -EINVAL);
	assert(mitee_rpc_dispatch_init(&rpc, &ops, &data) == 0);
	assert(rpc.closed == false && rpc.async == false);
	assert(mitee_rpc_callback_register(&rpc, 1, 2, NULL) == -EINVAL);
	assert(mitee_rpc_callback_register(&rpc, 1, 2, cb1) == 0);
	assert(list_empty(&rpc.list) == false);
	assert(mitee_rpc_callback_register(&rpc, 1, 2, cb2) == 0);
	assert(rpc.list.next->next == &rpc.list);
	assert(mitee_rpc_callback_register_context(&rpc, 2, 3, NULL, NULL) == -EINVAL);
	assert(mitee_rpc_callback_register_context(&rpc, 2, 3, cbctx, &data) == 0);
	assert(mitee_rpc_callback_unregister(&rpc, 1, 2) == 0);
	assert(mitee_rpc_callback_unregister(&rpc, 1, 2) == -ENOENT);
	mitee_rpc_dispatch_cancel(&rpc);
	assert(rpc.async == true && rpc.waitqueue.closed == true);
	assert(mitee_rpc_callback_register(&rpc, 4, 5, cb1) == -ESHUTDOWN);
	mitee_rpc_dispatch_close(&rpc);
	assert(rpc.closed == true && list_empty(&rpc.list));

	/* waitqueue cancel/close */
	{
		struct mitee_rpc_waitqueue q;
		e1 = calloc(1, sizeof(*e1));
		e2 = calloc(1, sizeof(*e2));
		mitee_rpc_waitqueue_init(&q);
		INIT_LIST_HEAD(&e1->link); init_completion(&e1->done);
		INIT_LIST_HEAD(&e2->link); init_completion(&e2->done);
		list_add_tail(&e1->link, &q.entries);
		list_add_tail(&e2->link, &q.entries);
		mitee_rpc_waitqueue_cancel(&q);
		assert(q.closed == true && e1->done.done == 1 && e2->done.done == 1);
		mitee_rpc_waitqueue_close(&q);
		assert(list_empty(&q.entries));
	}
	/* dispatch_call paths */
	{
		struct mitee_rpc_dispatch r2 = {};
		u8 arg[64] = {};
		mitee_rpc_dispatch_init(&r2, &ops, &data);
		/* cmd 3 timestamp */
		*(u32 *)(arg + 0) = 3;
		*(u32 *)(arg + 28) = 1;
		arg[32] = 2;
		assert(mitee_rpc_dispatch_call(&r2, arg, sizeof(arg)) == 0);
		assert(*(u32 *)(arg + 20) == 0);
		assert(*(u64 *)(arg + 40) == 123456);
		/* cmd 4 immediate complete */
		memset(arg, 0, sizeof(arg));
		*(u32 *)(arg + 0) = 4;
		*(u32 *)(arg + 28) = 1;
		arg[32] = 1;
		*(u64 *)(arg + 40) = 1;
		*(u32 *)(arg + 48) = 7;
		assert(mitee_rpc_dispatch_call(&r2, arg, sizeof(arg)) == 0);
		assert(*(u32 *)(arg + 20) == 0);
		/* cmd 90 invoke callback */
		assert(mitee_rpc_callback_register(&r2, 1, 2, cb1) == 0);
		memset(arg, 0, sizeof(arg));
		*(u32 *)(arg + 0) = 90;
		*(u32 *)(arg + 28) = 1;
		arg[32] = 1;
		*(u32 *)(arg + 40) = 2;
		*(u32 *)(arg + 48) = 1;
		assert(mitee_rpc_dispatch_call(&r2, arg, sizeof(arg)) == 0);
		assert(*(u32 *)(arg + 20) == 1);
	}
	printf("host rpc tests: ALL PASS\n");
	return 0;
}
