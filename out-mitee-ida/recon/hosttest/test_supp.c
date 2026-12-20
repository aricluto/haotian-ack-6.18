#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/slab.h>
#include "mitee_supp.h"
#include "mitee_tee.h"

extern void mitee_get_version(struct tee_device *teedev,
			      struct tee_ioctl_version_data *vers);

void mitee_get_version(struct tee_device *teedev,
		       struct tee_ioctl_version_data *vers)
{
	(void)teedev;
	(void)vers;
}

int mitee_memory_register(struct tee_context *ctx, struct tee_shm *shm,
			  struct page **pages, size_t num_pages,
			  unsigned long start)
{
	(void)ctx;
	(void)shm;
	(void)pages;
	(void)num_pages;
	(void)start;
	return 0;
}

int mitee_memory_unregister(struct tee_context *ctx, struct tee_shm *shm)
{
	(void)ctx;
	(void)shm;
	return 0;
}

static int put_calls;
static struct tee_shm *put_last;

void hosttest_tee_shm_put(struct tee_shm *shm)
{
	put_calls++;
	put_last = shm;
}

static int get_calls;
static struct tee_context *get_ctx;
static int get_id;
static struct tee_shm *get_ret;
static void (*wait_schedule_cb)(void);
static int prepare_result;

struct tee_shm *hosttest_tee_shm_get_from_id(struct tee_context *ctx, int id)
{
	get_calls++;
	get_ctx = ctx;
	get_id = id;
	return get_ret;
}

void hosttest_wait_schedule(void)
{
	if (wait_schedule_cb)
		wait_schedule_cb();
}

int hosttest_prepare_to_wait_result(void)
{
	return prepare_result;
}

enum sim_mode {
	SIM_TIMEOUT = 0,
	SIM_OK,
	SIM_PICKED,
	SIM_ABORT,
};

static int sim_mode;
static struct mitee_supp *sim_supp;
static struct tee_shm *sim_shm;
static u32 sim_ret;
static int timeout_calls;
static int wait_calls;
static unsigned long timeout_arg;
static struct mitee_supp_request *seen_req;
static u32 seen_func;
static u32 seen_count;
static u32 seen_attr;
static u64 seen_a;
static u64 seen_b;
static u64 seen_c;
static int seen_shm_alloc;

static void sim_reset(void)
{
	sim_mode = SIM_TIMEOUT;
	sim_supp = NULL;
	sim_shm = NULL;
	sim_ret = 0;
	timeout_calls = 0;
	wait_calls = 0;
	timeout_arg = 0;
	seen_req = NULL;
	seen_func = 0;
	seen_count = 0;
	seen_attr = 0;
	seen_a = 0;
	seen_b = 0;
	seen_c = 0;
	seen_shm_alloc = 0;
	get_calls = 0;
	get_ctx = NULL;
	get_id = 0;
	get_ret = NULL;
	wait_schedule_cb = NULL;
	prepare_result = 0;
}

static void capture_req(struct mitee_supp_request *req)
{
	seen_req = req;
	seen_func = req->func;
	seen_count = req->count;
	seen_shm_alloc = req->shm_alloc;
	if (req->params && req->count) {
		seen_attr = (u32)req->params[0].attr;
		seen_a = req->params[0].u.value.a;
		seen_b = req->params[0].u.value.b;
		seen_c = req->params[0].u.value.c;
	}
}

unsigned long hosttest_wait_for_completion_timeout(struct completion *c,
						   unsigned long timeout)
{
	struct mitee_supp_request *req =
		container_of(c, struct mitee_supp_request, done);

	timeout_calls++;
	timeout_arg = timeout;
	capture_req(req);
	switch (sim_mode) {
	case SIM_OK:
		req->queued = false;
		list_del(&req->link);
		if (sim_supp && sim_supp->queued)
			sim_supp->queued--;
		req->id = 0;
		req->ret = sim_ret;
		req->allocated_shm = sim_shm;
		complete(c);
		return 1;
	case SIM_PICKED:
		req->queued = false;
		list_del(&req->link);
		if (sim_supp && sim_supp->queued)
			sim_supp->queued--;
		req->id = 99;
		req->allocated_shm = sim_shm;
		return 0;
	case SIM_ABORT:
		mitee_supp_cancel(sim_supp);
		return 1;
	default:
		return 0;
	}
}

void hosttest_wait_for_completion(struct completion *c)
{
	struct mitee_supp_request *req =
		container_of(c, struct mitee_supp_request, done);

	wait_calls++;
	assert(req->id == 99);
	req->id = 0;
	req->ret = sim_ret;
	complete(c);
}

static struct inode *last_inode;
static struct file *last_file;
static int open_calls;
static int release_calls;
static int open_ret;
static int release_ret;
static int core_ioctl_calls;
static unsigned int last_cmd;
static unsigned long last_arg;
static long core_ioctl_ret;
static struct mitee_tee *ioctl_tee;
static struct tee_shm ioctl_shms[6];
static u32 stub_recv_count;

static int core_open(struct inode *inode, struct file *file)
{
	open_calls++;
	last_inode = inode;
	last_file = file;
	return open_ret;
}

static int core_release(struct inode *inode, struct file *file)
{
	release_calls++;
	last_inode = inode;
	last_file = file;
	return release_ret;
}

static long core_unlocked_ioctl(struct file *file, unsigned int cmd,
				unsigned long arg)
{
	u32 i;

	core_ioctl_calls++;
	last_file = file;
	last_cmd = cmd;
	last_arg = arg;
	if (cmd == TEE_IOC_SUPPL_RECV) {
		assert(ioctl_tee != NULL);
		assert(ioctl_tee->supp.suspended == true);
		for (i = 0; i < stub_recv_count; i++)
			ioctl_tee->supp.recv_shm[i] = &ioctl_shms[i];
		ioctl_tee->supp.recv_count = stub_recv_count;
	}
	return core_ioctl_ret;
}

static const struct file_operations core_ops = {
	.open = core_open,
	.release = core_release,
	.unlocked_ioctl = core_unlocked_ioctl,
};

static void setup_tee(struct mitee_tee *tee)
{
	memset(tee, 0, sizeof(*tee));
	mitee_supp_init(&tee->supp);
	tee->published = true;
}

static void open_supp(struct mitee_tee *tee, struct tee_device *dev,
		      struct tee_context *ctx)
{
	memset(dev, 0, sizeof(*dev));
	memset(ctx, 0, sizeof(*ctx));
	dev->drvdata = tee;
	ctx->teedev = dev;
	assert(mitee_supp_open(ctx) == 0);
}

static void queue_req(struct mitee_supp *supp, struct mitee_supp_request *req)
{
	INIT_LIST_HEAD(&req->link);
	init_completion(&req->done);
	req->queued = true;
	list_add_tail(&req->link, &supp->notifier);
	supp->queued++;
}

static struct mitee_supp *wait_supp;
static struct mitee_supp_request *wait_req;

static void wait_enqueue_cb(void)
{
	if (wait_supp && wait_req) {
		queue_req(wait_supp, wait_req);
		wait_supp = NULL;
	}
}

int main(void)
{
	struct mitee_tee tee;
	struct tee_device dev;
	struct tee_device dev2;
	struct tee_context ctx1;
	struct tee_context ctx2;
	struct tee_shm shm;
	struct tee_shm shm2;
	struct tee_shm *ret;
	struct tee_param params[3];
	struct tee_param params_req[3];
	struct mitee_supp_request r1;
	struct mitee_supp_request r2;
	struct inode inode;
	struct file file;
	const struct file_operations *hooked;
	u32 i;

	/* init */
	memset(&tee, 0, sizeof(tee));
	mitee_supp_init(&tee.supp);
	assert(tee.supp.sync_id == -1);
	assert(tee.supp.next_id == 1);
	assert(tee.supp.queued == 0);
	assert(tee.supp.closed == false);
	assert(list_empty(&tee.supp.notifier));
	assert(tee.supp.notifier.next == &tee.supp.notifier);
	assert(tee.supp.notifier.prev == &tee.supp.notifier);
	assert(sizeof(tee.supp.recv_shm) == 48);

	/* request_inner validation and missing ctx */
	sim_reset();
	memset(params, 0, sizeof(params));
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	assert(mitee_supp_request_inner(&tee.supp, 1, 7, params, NULL, NULL) ==
	       (u32)-65530);
	assert(timeout_calls == 0);
	assert(mitee_supp_request_inner(&tee.supp, 1, 1, params, NULL, NULL) ==
	       (u32)-65522);
	assert(timeout_calls == 0);

	/* shm_alloc / shm_free with an opened supplicant context */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	assert(tee.supp.ctx == &ctx1);
	assert(ctx1.cap_memref_null == true);

	/* alloc: success with a completed request */
	sim_reset();
	sim_mode = SIM_OK;
	sim_supp = &tee.supp;
	sim_shm = &shm;
	sim_ret = 0;
	assert(mitee_supp_shm_alloc(&tee, 0x4000) == &shm);
	assert(timeout_calls == 1 && timeout_arg == 2500);
	assert(seen_func == 6 && seen_count == 1 && seen_shm_alloc == 1);
	assert(seen_attr == TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT);
	assert(seen_a == 0 && seen_b == 0x4000 && seen_c == 0);
	assert(tee.supp.queued == 0 && list_empty(&tee.supp.notifier));

	/* alloc: error mapping */
	sim_reset();
	sim_mode = SIM_OK;
	sim_supp = &tee.supp;
	sim_shm = NULL;
	sim_ret = (u32)-65530;
	ret = mitee_supp_shm_alloc(&tee, 16);
	assert(IS_ERR(ret) && PTR_ERR(ret) == -EINVAL);
	sim_ret = (u32)-65524;
	ret = mitee_supp_shm_alloc(&tee, 16);
	assert(IS_ERR(ret) && PTR_ERR(ret) == -ENOMEM);
	sim_ret = 0;
	ret = mitee_supp_shm_alloc(&tee, 16);
	assert(IS_ERR(ret) && PTR_ERR(ret) == -EINVAL);
	assert(tee.supp.queued == 0 && list_empty(&tee.supp.notifier));

	/* alloc: timeout while still queued */
	sim_reset();
	sim_supp = &tee.supp;
	ret = mitee_supp_shm_alloc(&tee, 16);
	assert(IS_ERR(ret) && PTR_ERR(ret) == -ENOMEM);
	assert(timeout_calls == 1 && timeout_arg == 2500);
	assert(tee.supp.queued == 0 && list_empty(&tee.supp.notifier));

	/* alloc: picked by recv, then completed by send */
	sim_reset();
	sim_mode = SIM_PICKED;
	sim_supp = &tee.supp;
	sim_shm = &shm2;
	sim_ret = 0;
	assert(mitee_supp_shm_alloc(&tee, 32) == &shm2);
	assert(timeout_calls == 1 && wait_calls == 1);
	assert(seen_func == 6 && seen_b == 32);
	assert(tee.supp.queued == 0);

	/* alloc: cancelled while queued */
	sim_reset();
	sim_mode = SIM_ABORT;
	sim_supp = &tee.supp;
	ret = mitee_supp_shm_alloc(&tee, 64);
	assert(IS_ERR(ret) && PTR_ERR(ret) == -ENOMEM);
	assert(tee.supp.closed == true);
	assert(tee.supp.queued == 0 && list_empty(&tee.supp.notifier));

	/* request wrapper */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	sim_mode = SIM_OK;
	sim_supp = &tee.supp;
	sim_ret = 0;
	params[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	assert(mitee_supp_request(&tee.supp, 3, 2, params) == 0);
	assert(timeout_calls == 1);
	assert(seen_func == 3 && seen_count == 2 && seen_shm_alloc == 0);
	assert(tee.supp.queued == 0);

	/* free: success, expected_ctx and shm id propagation, tee_shm_put */
	sim_reset();
	sim_mode = SIM_OK;
	sim_supp = &tee.supp;
	sim_ret = 0;
	memset(&shm, 0, sizeof(shm));
	shm.id = 7;
	shm.ctx = &ctx1;
	put_calls = 0;
	put_last = NULL;
	assert(mitee_supp_shm_free(&tee, &shm) == 0);
	assert(seen_func == 7 && seen_count == 1 && seen_shm_alloc == 0);
	assert(seen_attr == TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT);
	assert(seen_a == 0 && seen_b == 7 && seen_c == 0);
	assert(put_calls == 1 && put_last == &shm);

	/* free: negative id is sign extended */
	sim_reset();
	sim_mode = SIM_OK;
	sim_supp = &tee.supp;
	sim_ret = 0;
	shm.id = -3;
	shm.ctx = &ctx1;
	assert(mitee_supp_shm_free(&tee, &shm) == 0);
	assert(seen_b == (u64)(s64)-3);

	/* free: error status is returned after tee_shm_put */
	sim_reset();
	sim_mode = SIM_OK;
	sim_supp = &tee.supp;
	sim_ret = (u32)-65530;
	shm.id = 9;
	shm.ctx = &ctx1;
	put_calls = 0;
	assert(mitee_supp_shm_free(&tee, &shm) == (u32)-65530);
	assert(put_calls == 1 && put_last == &shm);

	/* free: expected_ctx mismatch is rejected before queueing */
	memset(&dev2, 0, sizeof(dev2));
	memset(&ctx2, 0, sizeof(ctx2));
	dev2.drvdata = &tee;
	ctx2.teedev = &dev2;
	sim_reset();
	sim_supp = &tee.supp;
	shm.id = 11;
	shm.ctx = &ctx2;
	put_calls = 0;
	assert(mitee_supp_shm_free(&tee, &shm) == (u32)-65522);
	assert(timeout_calls == 0);
	assert(put_calls == 1 && put_last == &shm);

	/* open / release state machine */
	setup_tee(&tee);
	memset(&dev, 0, sizeof(dev));
	memset(&ctx1, 0, sizeof(ctx1));
	memset(&ctx2, 0, sizeof(ctx2));
	dev.drvdata = &tee;
	ctx1.teedev = &dev;
	ctx2.teedev = &dev;
	assert(mitee_supp_open(&ctx1) == 0);
	assert(tee.supp.ctx == &ctx1);
	assert(ctx1.cap_memref_null == true);
	assert(mitee_supp_open(&ctx2) == -EBUSY);
	assert(tee.supp.ctx == &ctx1 && ctx2.cap_memref_null == false);
	mitee_supp_release(&ctx2);
	assert(tee.supp.ctx == &ctx1);
	mitee_supp_release(&ctx1);
	assert(tee.supp.ctx == NULL);
	tee.supp.closed = true;
	assert(mitee_supp_open(&ctx1) == -ESHUTDOWN);
	tee.supp.closed = false;
	tee.published = false;
	assert(mitee_supp_open(&ctx1) == -ESHUTDOWN);
	tee.published = true;
	assert(mitee_supp_open(&ctx1) == 0);
	mitee_supp_release(&ctx1);
	assert(tee.supp.ctx == NULL);

	/* abort_locked: notifier list and idr entries */
	setup_tee(&tee);
	memset(&r1, 0, sizeof(r1));
	memset(&r2, 0, sizeof(r2));
	INIT_LIST_HEAD(&r1.link);
	init_completion(&r1.done);
	r1.id = 5;
	r1.queued = true;
	INIT_LIST_HEAD(&r2.link);
	init_completion(&r2.done);
	list_add_tail(&r1.link, &tee.supp.notifier);
	tee.supp.queued = 2;
	r2.id = idr_alloc(&tee.supp.ids, &r2, 1, 100, GFP_KERNEL);
	assert(r2.id == 1);
	mitee_supp_abort_locked(&tee.supp);
	assert(list_empty(&tee.supp.notifier));
	assert(r1.queued == false && r1.id == 5);
	assert(r1.ret == (u32)-65522 && r1.done.done == 1);
	assert(r2.id == 0 && r2.ret == (u32)-65522 && r2.done.done == 1);
	assert(idr_find(&tee.supp.ids, 1) == NULL);
	assert(tee.supp.queued == 0 && tee.supp.sync_id == -1);

	/* cancel marks closed and aborts queued work */
	memset(&r1, 0, sizeof(r1));
	INIT_LIST_HEAD(&r1.link);
	init_completion(&r1.done);
	r1.queued = true;
	list_add_tail(&r1.link, &tee.supp.notifier);
	tee.supp.queued = 1;
	mitee_supp_cancel(&tee.supp);
	assert(tee.supp.closed == true);
	assert(r1.queued == false && r1.ret == (u32)-65522);
	assert(r1.done.done == 1 && tee.supp.queued == 0);

	/* device_init validation and cdev hook installation */
	setup_tee(&tee);
	memset(&dev, 0, sizeof(dev));
	dev.drvdata = &tee;
	tee.supplicant = &dev;
	dev.cdev.ops = NULL;
	assert(mitee_supp_device_init(&tee) == -EINVAL);
	assert(tee.supp.core_fops == NULL);
	{
		const struct file_operations miss_open = {
			.release = core_release,
			.unlocked_ioctl = core_unlocked_ioctl,
		};
		const struct file_operations miss_release = {
			.open = core_open,
			.unlocked_ioctl = core_unlocked_ioctl,
		};
		const struct file_operations miss_ioctl = {
			.open = core_open,
			.release = core_release,
		};
		dev.cdev.ops = &miss_open;
		assert(mitee_supp_device_init(&tee) == -EINVAL);
		dev.cdev.ops = &miss_release;
		assert(mitee_supp_device_init(&tee) == -EINVAL);
		dev.cdev.ops = &miss_ioctl;
		assert(mitee_supp_device_init(&tee) == -EINVAL);
		assert(dev.cdev.ops == &miss_ioctl);
	}
	dev.cdev.ops = &core_ops;
	assert(mitee_supp_device_init(&tee) == 0);
	assert(tee.supp.core_fops == (void *)&core_ops);
	hooked = dev.cdev.ops;
	assert(hooked != NULL && hooked != &core_ops);
	assert(hooked->open != NULL && hooked->release != NULL);
	assert(hooked->unlocked_ioctl != NULL);

	/* file_open hook forwards to the original cdev fops */
	memset(&inode, 0, sizeof(inode));
	memset(&file, 0, sizeof(file));
	inode.i_cdev = &dev.cdev;
	open_calls = 0;
	open_ret = 101;
	assert(hooked->open(&inode, &file) == 101);
	assert(open_calls == 1 && last_inode == &inode && last_file == &file);

	/* file_release hook clears the supp ctx, aborts, then forwards */
	file.private_data = &ctx1;
	assert(mitee_supp_open(&ctx1) == 0);
	memset(&r1, 0, sizeof(r1));
	INIT_LIST_HEAD(&r1.link);
	init_completion(&r1.done);
	r1.queued = true;
	list_add_tail(&r1.link, &tee.supp.notifier);
	tee.supp.queued = 1;
	release_calls = 0;
	release_ret = 202;
	assert(hooked->release(&inode, &file) == 202);
	assert(release_calls == 1 && last_inode == &inode && last_file == &file);
	assert(tee.supp.ctx == NULL);
	assert(r1.queued == false && r1.ret == (u32)-65522);
	assert(r1.done.done == 1 && tee.supp.queued == 0);

	/* ioctl hook: pass-through and TEE_IOC_SUPPL_RECV shm cleanup */
	file.private_data = &ctx1;
	ioctl_tee = &tee;
	core_ioctl_calls = 0;
	core_ioctl_ret = 0x77;
	assert(hooked->unlocked_ioctl(&file, 0x1234, 0x9988) == 0x77);
	assert(core_ioctl_calls == 1 && last_file == &file);
	assert(last_cmd == 0x1234 && last_arg == 0x9988);
	assert(tee.supp.suspended == false);

	core_ioctl_calls = 0;
	core_ioctl_ret = 0x55;
	stub_recv_count = 3;
	put_calls = 0;
	put_last = NULL;
	assert(hooked->unlocked_ioctl(&file, TEE_IOC_SUPPL_RECV, 0x4567) ==
	       0x55);
	assert(core_ioctl_calls == 1 && last_file == &file);
	assert(last_cmd == TEE_IOC_SUPPL_RECV && last_arg == 0x4567);
	assert(put_calls == 3 && put_last == &ioctl_shms[2]);
	for (i = 0; i < 6; i++)
		assert(tee.supp.recv_shm[i] == NULL);
	assert(tee.supp.recv_count == 0 && tee.supp.suspended == false);

	core_ioctl_calls = 0;
	core_ioctl_ret = 0;
	stub_recv_count = 0;
	put_calls = 0;
	assert(hooked->unlocked_ioctl(&file, TEE_IOC_SUPPL_RECV, 0) == 0);
	assert(put_calls == 0 && tee.supp.recv_count == 0);
	assert(tee.supp.suspended == false);

	/* desc and ops table */
	{
		const struct tee_driver_ops *ops = mitee_supp_desc.ops;

		assert(mitee_supp_desc.name != NULL);
		assert(strcmp(mitee_supp_desc.name, "mitee-supp") == 0);
		assert(mitee_supp_desc.owner == THIS_MODULE);
		assert(mitee_supp_desc.flags == TEE_DESC_PRIVILEGED);
		assert(ops != NULL);
		assert(ops->get_version == mitee_get_version);
		assert(ops->open == mitee_supp_open);
		assert(ops->release == mitee_supp_release);
		assert(ops->supp_recv == mitee_supp_recv);
		assert(ops->supp_send == mitee_supp_send);
		assert(ops->shm_register == mitee_memory_register);
		assert(ops->shm_unregister == mitee_memory_unregister);
	}

	/* recv: gates, param cleanup and validation */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	{
		u32 func = 0xffffffff;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -EINVAL);
		tee.supp.suspended = true;
		cnt = 0;
		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -EINVAL);

		memset(params, 0, sizeof(params));
		memset(&shm, 0, sizeof(shm));
		params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT;
		params[0].u.memref.shm = &shm;
		params[1].attr = 0;
		cnt = 2;
		put_calls = 0;
		put_last = NULL;
		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -EINVAL);
		assert(put_calls == 1 && put_last == &shm);

		memset(params, 0, sizeof(params));
		params[0].attr = TEE_IOCTL_PARAM_ATTR_META;
		params[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT;
		cnt = 2;
		put_calls = 0;
		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -EINVAL);
		assert(put_calls == 0);

		memset(params, 0, sizeof(params));
		cnt = 1;
		tee.supp.closed = true;
		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -ESHUTDOWN);
		tee.supp.closed = false;
		tee.supp.ctx = &ctx2;
		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -ESHUTDOWN);
		tee.supp.ctx = &ctx1;
		tee.supp.sync_id = 4;
		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -EINVAL);
		tee.supp.sync_id = -1;
	}

	/* recv: sync request delivery, id allocation and param copy */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&shm, 0, sizeof(shm));
	memset(&r1, 0, sizeof(r1));
	shm.refcount.refs = 1;
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params_req[0].u.value.a = 0x1111;
	params_req[0].u.value.b = 0x2222;
	params_req[0].u.value.c = 0x3333;
	params_req[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT;
	params_req[1].u.memref.shm_offs = 0x40;
	params_req[1].u.memref.size = 0x80;
	params_req[1].u.memref.shm = &shm;
	r1.params = params_req;
	r1.count = 2;
	r1.func = 0x42;
	queue_req(&tee.supp, &r1);
	{
		u32 func = 0;
		u32 cnt = 2;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == 0);
		assert(func == 0x42 && cnt == 2);
		assert(r1.queued == false && r1.id == 1);
		assert(list_empty(&tee.supp.notifier));
		assert(tee.supp.queued == 0);
		assert(tee.supp.sync_id == 1 && tee.supp.next_id == 2);
		assert(idr_find(&tee.supp.ids, 1) == &r1);
		assert(memcmp(params, params_req, sizeof(params_req)) == 0);
		assert(shm.refcount.refs == 2);
		assert(tee.supp.recv_count == 1);
		assert(tee.supp.recv_shm[0] == &shm);
	}

	/* recv: meta response layout */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params_req[0].u.value.a = 7;
	params_req[0].u.value.b = 8;
	params_req[0].u.value.c = 9;
	r1.params = params_req;
	r1.count = 1;
	r1.func = 9;
	queue_req(&tee.supp, &r1);
	params[0].attr = TEE_IOCTL_PARAM_ATTR_META;
	{
		u32 func = 0;
		u32 cnt = 2;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == 0);
		assert(func == 9 && cnt == 2);
		assert(params[0].attr == 0x103);
		assert(params[0].u.value.a == 1);
		assert(params[0].u.value.b == 0 && params[0].u.value.c == 0);
		assert(memcmp(&params[1], &params_req[0],
			      sizeof(params_req[0])) == 0);
		assert(tee.supp.sync_id == -1);
		assert(idr_find(&tee.supp.ids, 1) == &r1);
		assert(tee.supp.recv_count == 0);
	}

	/* recv: count too small keeps the request queued */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	r1.params = params_req;
	r1.count = 2;
	r1.func = 1;
	queue_req(&tee.supp, &r1);
	{
		u32 func = 0;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -EINVAL);
		assert(r1.queued == true && r1.id == 0);
		assert(tee.supp.queued == 1);
		assert(!list_empty(&tee.supp.notifier));
		assert(tee.supp.sync_id == -1);
	}

	/* recv: zero-count request */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(&r1, 0, sizeof(r1));
	r1.func = 5;
	queue_req(&tee.supp, &r1);
	{
		u32 func = 0;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == 0);
		assert(func == 5 && cnt == 0);
		assert(r1.queued == false && r1.id == 1);
		assert(tee.supp.sync_id == 1);
	}

	/* recv: next_id limit and idr exhaustion */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(&r1, 0, sizeof(r1));
	queue_req(&tee.supp, &r1);
	tee.supp.next_id = 0x7fffffff;
	{
		u32 func = 0;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -ENOSPC);
		assert(r1.queued == true && r1.id == 0);
	}
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(&r1, 0, sizeof(r1));
	memset(&r2, 0, sizeof(r2));
	tee.supp.next_id = 1;
	for (i = 0; i < 64; i++)
		assert(idr_alloc(&tee.supp.ids, &r2, 1, 100000, GFP_KERNEL) ==
		       (int)i + 1);
	queue_req(&tee.supp, &r1);
	{
		u32 func = 0;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == -ENOSPC);
		assert(r1.queued == true && r1.id == 0);
	}

	/* recv: waits for a queued request, then delivers it */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	memset(&r1, 0, sizeof(r1));
	r1.func = 0x77;
	wait_supp = &tee.supp;
	wait_req = &r1;
	wait_schedule_cb = wait_enqueue_cb;
	{
		u32 func = 0;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) == 0);
		assert(func == 0x77 && cnt == 0);
		assert(wait_supp == NULL);
		assert(r1.queued == false && r1.id == 1);
	}
	wait_schedule_cb = NULL;

	/* recv: interrupt during wait returns the wait error */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	tee.supp.suspended = true;
	memset(params, 0, sizeof(params));
	prepare_result = -ERESTARTSYS;
	{
		u32 func = 0;
		u32 cnt = 1;

		assert(mitee_supp_recv(&ctx1, &func, &cnt, params) ==
		       -ERESTARTSYS);
	}
	prepare_result = 0;

	/* send: closed and ctx mismatch */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	params[0].attr = 0x103;
	params[0].u.value.a = 1;
	tee.supp.closed = true;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -ESHUTDOWN);
	tee.supp.closed = false;
	tee.supp.ctx = &ctx2;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -ESHUTDOWN);
	tee.supp.ctx = &ctx1;

	/* send: meta header validation */
	tee.supp.sync_id = -1;
	assert(mitee_supp_send(&ctx1, 0, 0, params) == -EINVAL);
	params[0].attr = TEE_IOCTL_PARAM_ATTR_META;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -EINVAL);
	params[0].attr = TEE_IOCTL_PARAM_ATTR_META |
			 TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[0].u.value.a = 0;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -EINVAL);
	params[0].u.value.a = 0x7fffffff;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -EINVAL);
	params[0].u.value.a = 1;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -ENOENT);

	/* send: sync request errors */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	r1.params = params_req;
	r1.count = 1;
	assert(idr_alloc(&tee.supp.ids, &r1, 5, 100, GFP_KERNEL) == 5);
	r1.id = 5;
	tee.supp.sync_id = 5;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	assert(mitee_supp_send(&ctx1, 0, 0, params) == -EINVAL);
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -EINVAL);
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	tee.supp.sync_id = 6;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -ENOENT);
	tee.supp.sync_id = 5;

	/* send: sync success, output params updated, request completed */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	memset(&shm, 0, sizeof(shm));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT;
	params_req[0].u.value.a = 1;
	params_req[0].u.value.b = 2;
	params_req[0].u.value.c = 3;
	params_req[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	params_req[1].u.value.a = 4;
	params_req[1].u.value.b = 5;
	params_req[1].u.value.c = 6;
	params_req[2].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT;
	params_req[2].u.memref.shm_offs = 0x20;
	params_req[2].u.memref.size = 0x30;
	params_req[2].u.memref.shm = &shm;
	r1.params = params_req;
	r1.count = 3;
	assert(idr_alloc(&tee.supp.ids, &r1, 5, 100, GFP_KERNEL) == 5);
	r1.id = 5;
	tee.supp.sync_id = 5;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT;
	params[0].u.value.a = 11;
	params[0].u.value.b = 12;
	params[0].u.value.c = 13;
	params[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	params[1].u.value.a = 21;
	params[1].u.value.b = 22;
	params[1].u.value.c = 23;
	params[2].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT;
	params[2].u.memref.shm_offs = 0x99;
	params[2].u.memref.size = 0x77;
	params[2].u.memref.shm = (void *)0x1234;
	assert(mitee_supp_send(&ctx1, 0, 3, params) == 0);
	assert(r1.ret == 0 && r1.done.done == 1);
	assert(r1.id == 0 && tee.supp.sync_id == -1);
	assert(idr_find(&tee.supp.ids, 5) == NULL);
	assert(r1.params[0].u.value.a == 1);
	assert(r1.params[0].u.value.b == 2);
	assert(r1.params[0].u.value.c == 3);
	assert(r1.params[1].u.value.a == 21);
	assert(r1.params[1].u.value.b == 22);
	assert(r1.params[1].u.value.c == 23);
	assert(r1.params[2].u.memref.size == 0x77);
	assert(r1.params[2].u.memref.shm_offs == 0x20);
	assert(r1.params[2].u.memref.shm == &shm);

	/* send: meta mode success */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	r1.params = params_req;
	r1.count = 1;
	assert(idr_alloc(&tee.supp.ids, &r1, 3, 100, GFP_KERNEL) == 3);
	r1.id = 3;
	tee.supp.sync_id = -1;
	params[0].attr = 0x103;
	params[0].u.value.a = 3;
	params[0].u.value.b = 0;
	params[0].u.value.c = 0;
	params[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[1].u.value.a = 0xaa;
	params[1].u.value.b = 0xbb;
	params[1].u.value.c = 0xcc;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == -EINVAL);
	assert(mitee_supp_send(&ctx1, 0, 2, params) == 0);
	assert(r1.ret == 0 && r1.done.done == 1);
	assert(r1.id == 0 && idr_find(&tee.supp.ids, 3) == NULL);
	assert(tee.supp.sync_id == -1);
	assert(r1.params[0].u.value.a == 0xaa);
	assert(r1.params[0].u.value.b == 0xbb);
	assert(r1.params[0].u.value.c == 0xcc);

	/* send: nonzero ret propagates and still updates output params */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	r1.params = params_req;
	r1.count = 1;
	assert(idr_alloc(&tee.supp.ids, &r1, 5, 100, GFP_KERNEL) == 5);
	r1.id = 5;
	tee.supp.sync_id = 5;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	params[0].u.value.a = 7;
	params[0].u.value.b = 8;
	params[0].u.value.c = 9;
	assert(mitee_supp_send(&ctx1, 0xFFFF000A, 1, params) == 0);
	assert(r1.ret == 0xFFFF000A && r1.done.done == 1);
	assert(r1.params[0].u.value.a == 7);
	assert(r1.params[0].u.value.b == 8);
	assert(r1.params[0].u.value.c == 9);
	assert(tee.supp.sync_id == -1 && r1.id == 0);

	/* send: shm_alloc success */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	memset(&shm, 0, sizeof(shm));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	r1.params = params_req;
	r1.count = 1;
	r1.shm_alloc = true;
	assert(idr_alloc(&tee.supp.ids, &r1, 8, 100, GFP_KERNEL) == 8);
	r1.id = 8;
	tee.supp.sync_id = 8;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[0].u.value.a = 0;
	params[0].u.value.b = 0x4000;
	params[0].u.value.c = 9;
	get_calls = 0;
	get_ctx = NULL;
	get_id = 0;
	get_ret = &shm;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == 0);
	assert(get_calls == 1 && get_ctx == &ctx1 && get_id == 9);
	assert(r1.allocated_shm == &shm);
	assert(r1.ret == 0 && r1.done.done == 1);
	assert(r1.params[0].u.value.c == 9);

	/* send: shm_alloc rejects an out-of-range shm id */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	r1.params = params_req;
	r1.count = 1;
	r1.shm_alloc = true;
	assert(idr_alloc(&tee.supp.ids, &r1, 9, 100, GFP_KERNEL) == 9);
	r1.id = 9;
	tee.supp.sync_id = 9;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[0].u.value.c = 0;
	get_calls = 0;
	get_ret = &shm;
	assert(mitee_supp_send(&ctx1, 0, 1, params) == 0);
	assert(get_calls == 0);
	assert(r1.ret == (u32)-65530);
	assert(r1.allocated_shm == NULL);
	assert(r1.id == 0 && r1.done.done == 1);
	assert(tee.supp.sync_id == -1);

	/* send: shm_alloc lookup failure */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	r1.params = params_req;
	r1.count = 1;
	r1.shm_alloc = true;
	assert(idr_alloc(&tee.supp.ids, &r1, 10, 100, GFP_KERNEL) == 10);
	r1.id = 10;
	tee.supp.sync_id = 10;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[0].u.value.c = 0x7fffffff;
	get_calls = 0;
	get_id = 0;
	get_ret = ERR_PTR(-EINVAL);
	assert(mitee_supp_send(&ctx1, 0, 1, params) == 0);
	assert(get_calls == 1 && get_id == 0x7fffffff);
	assert(r1.ret == (u32)-65530);
	assert(r1.allocated_shm == NULL);
	assert(r1.id == 0 && r1.done.done == 1);

	/* send: shm_alloc with meta mode */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	memset(&shm, 0, sizeof(shm));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	r1.params = params_req;
	r1.count = 1;
	r1.shm_alloc = true;
	assert(idr_alloc(&tee.supp.ids, &r1, 4, 100, GFP_KERNEL) == 4);
	r1.id = 4;
	tee.supp.sync_id = -1;
	params[0].attr = 0x103;
	params[0].u.value.a = 4;
	params[0].u.value.b = 0;
	params[0].u.value.c = 0;
	params[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[1].u.value.c = 12;
	get_calls = 0;
	get_id = 0;
	get_ret = &shm;
	assert(mitee_supp_send(&ctx1, 0, 2, params) == 0);
	assert(get_calls == 1 && get_id == 12);
	assert(r1.allocated_shm == &shm);
	assert(r1.ret == 0 && r1.id == 0);
	assert(idr_find(&tee.supp.ids, 4) == NULL);

	/* send: shm_alloc skipped when ret is nonzero */
	setup_tee(&tee);
	open_supp(&tee, &dev, &ctx1);
	sim_reset();
	memset(params, 0, sizeof(params));
	memset(params_req, 0, sizeof(params_req));
	memset(&r1, 0, sizeof(r1));
	params_req[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	r1.params = params_req;
	r1.count = 1;
	r1.shm_alloc = true;
	assert(idr_alloc(&tee.supp.ids, &r1, 6, 100, GFP_KERNEL) == 6);
	r1.id = 6;
	tee.supp.sync_id = 6;
	params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	params[0].u.value.c = 5;
	get_calls = 0;
	get_ret = &shm;
	assert(mitee_supp_send(&ctx1, (u32)-65530, 1, params) == 0);
	assert(get_calls == 0);
	assert(r1.ret == (u32)-65530);
	assert(r1.allocated_shm == NULL);
	assert(r1.id == 0 && r1.done.done == 1);

	printf("host supp tests: ALL PASS\n");
	return 0;
}
