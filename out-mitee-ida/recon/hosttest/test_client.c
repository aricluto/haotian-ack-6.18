#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/tee_core.h>
#include <linux/vmalloc.h>
#include "mitee_client.h"
#include "mitee_rpc.h"
#include "mitee_smc_notify.h"
#include "mitee_tee.h"

#define SHM_MAGIC 0x6d656dU

struct test_msg {
	u32 cmd;
	u32 func;
	u32 session;
	u32 cancel_id;
	u32 pad;
	u32 ret;
	u32 ret_origin;
	u32 num_params;
	struct optee_msg_param params[6];
};

struct task_struct hosttest_current;

/* Extra stubs for the linked core/rpc_i2c modules (not exercised here). */
int mitee_tasks_stop(struct mitee_tasks *tasks)
{
	(void)tasks;
	return 0;
}

int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args)
{
	(void)owner;
	(void)args;
	return 0;
}

void mitee_smc_notify_init(mitee_call_fn fn)
{
	(void)fn;
}

void mitee_supp_cancel(struct mitee_supp *supp)
{
	(void)supp;
}

u32 mitee_supp_request(struct mitee_supp *supp, u32 func, u32 count,
		       struct tee_param *params)
{
	(void)supp;
	(void)func;
	(void)count;
	(void)params;
	return 0;
}

void mitee_tui_device_cancel(struct mitee_tui_device *device)
{
	(void)device;
}

int mitee_rpc_dispatch_call(struct mitee_rpc_dispatch *rpc, void *arg,
			    size_t len)
{
	(void)rpc;
	(void)arg;
	(void)len;
	return 0;
}

void mitee_rpc_dispatch_cancel(struct mitee_rpc_dispatch *rpc)
{
	(void)rpc;
}

u32 mitee_rpc_shm_alloc(struct mitee_tee *tee, void *arg)
{
	(void)tee;
	(void)arg;
	return 0;
}

u32 mitee_rpc_shm_free(struct mitee_tee *tee, void *arg)
{
	(void)tee;
	(void)arg;
	return 0;
}

struct i2c_adapter *i2c_get_adapter(int nr)
{
	(void)nr;
	return NULL;
}

void i2c_put_adapter(struct i2c_adapter *adap)
{
	(void)adap;
}

int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
	(void)adap;
	(void)msgs;
	(void)num;
	return 0;
}

void *vmap(struct page **pages, unsigned int count, unsigned long flags,
	   pgprot_t prot)
{
	(void)pages;
	(void)count;
	(void)flags;
	(void)prot;
	return NULL;
}

void vunmap(const void *addr)
{
	(void)addr;
}

static int alloc_fail_next;
int hosttest_alloc_fail(void)
{
	if (alloc_fail_next) {
		alloc_fail_next = 0;
		return 1;
	}
	return 0;
}

/* tasks_call simulation */
static int tasks_calls;
static int tasks_ret;
static size_t tasks_last_cap;
static struct test_msg tasks_last;
static struct test_msg tasks_hist[4];
static int tasks_hist_n;
static int (*tasks_hook_fn)(struct mitee_tee *tee, struct test_msg *msg,
			    size_t cap);
static struct mitee_tee *tasks_tee;
static int close_fail;

int mitee_tasks_call(struct mitee_tasks *tasks, void *arg, size_t capacity)
{
	struct test_msg *msg = arg;

	(void)tasks;
	tasks_calls++;
	tasks_last_cap = capacity;
	memset(&tasks_last, 0, sizeof(tasks_last));
	if (capacity > sizeof(tasks_last))
		capacity = sizeof(tasks_last);
	memcpy(&tasks_last, arg, capacity);
	if (tasks_hist_n < 4) {
		memset(&tasks_hist[tasks_hist_n], 0,
		       sizeof(tasks_hist[tasks_hist_n]));
		memcpy(&tasks_hist[tasks_hist_n], arg, capacity);
		tasks_hist_n++;
	}
	if (tasks_hook_fn)
		return tasks_hook_fn(tasks_tee, msg, capacity);
	return tasks_ret;
}

/* memory API simulation */
static struct tee_shm *alloc_owned_ret;
static int alloc_owned_calls;
static size_t alloc_owned_size;
static struct tee_context *alloc_owned_ctx;

struct tee_shm *mitee_memory_alloc_owned(struct tee_context *ctx, size_t size)
{
	alloc_owned_calls++;
	alloc_owned_ctx = ctx;
	alloc_owned_size = size;
	return alloc_owned_ret;
}

static struct tee_shm *get_ret;
static struct tee_shm *get_queue[8];
static int get_queue_n;
static int get_queue_idx;
static int get_calls;
static u64 get_last_id;
static bool get_last_by_handle;
static struct mitee_shm_registry *get_last_reg;

struct tee_shm *mitee_memory_get(struct mitee_shm_registry *reg, u64 id,
				 bool by_handle)
{
	get_calls++;
	get_last_reg = reg;
	get_last_id = id;
	get_last_by_handle = by_handle;
	if (get_queue_idx < get_queue_n)
		return get_queue[get_queue_idx++];
	return get_ret;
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

/* tee_shm handling */
static int shm_put_calls;
static struct tee_shm *shm_put_last;

void hosttest_tee_shm_put(struct tee_shm *shm)
{
	shm_put_calls++;
	shm_put_last = shm;
}

static int va_calls;
static size_t va_last_offs;
static struct tee_shm *va_last_shm;
static void *va_ret;
static int va_use_ret;

void *hosttest_tee_shm_get_va(struct tee_shm *shm, size_t offs)
{
	va_calls++;
	va_last_shm = shm;
	va_last_offs = offs;
	if (va_use_ret)
		return va_ret;
	return (char *)shm->kaddr + offs;
}

static int pa_calls;
static int pa_ret;
static phys_addr_t pa_val;
static int pa_use_val;

int hosttest_tee_shm_get_pa(struct tee_shm *shm, size_t offs,
			    phys_addr_t *pa)
{
	pa_calls++;
	if (pa_ret)
		return pa_ret;
	if (pa_use_val)
		*pa = pa_val;
	else
		*pa = shm->paddr + offs;
	return 0;
}

static int fd_calls;
static int fd_ret;

int mitee_tee_shm_get_fd(struct tee_shm *shm)
{
	(void)shm;
	fd_calls++;
	return fd_ret;
}

/* uuid */
static uuid_t client_uuid_out;
static int uuid_ret;
static int uuid_calls;
static u32 uuid_login;
static u8 uuid_data[16];

int tee_session_calc_client_uuid(uuid_t *uuid, u32 connection_method,
				 const u8 connection_data[16])
{
	uuid_calls++;
	uuid_login = connection_method;
	memcpy(uuid_data, connection_data, 16);
	if (uuid_ret)
		return uuid_ret;
	*uuid = client_uuid_out;
	return 0;
}

/* caller path check */
static struct file *exe_ret;
static struct file *exe_last;
static int fput_calls;
static struct file *fput_last;
static char path_out[128];
static char *d_path_err_ret;
static int d_path_calls;

struct file *get_file_rcu(struct file **f)
{
	exe_last = *f;
	return exe_ret;
}

void fput(struct file *f)
{
	fput_calls++;
	fput_last = f;
}

char *d_path(const struct path *path, char *buf, int buflen)
{
	(void)path;
	d_path_calls++;
	if (d_path_err_ret)
		return d_path_err_ret;
	strncpy(buf, path_out, buflen - 1);
	buf[buflen - 1] = '\0';
	return buf;
}

/* usercopy */
static int fail_copy_from;
static int fail_copy_to;
static int copy_from_calls;
static int copy_to_calls;

unsigned long hosttest_copy_from_user(void *to, const void *from,
				      unsigned long n)
{
	copy_from_calls++;
	if (fail_copy_from)
		return n;
	memcpy(to, from, n);
	return 0;
}

unsigned long hosttest_copy_to_user(void *to, const void *from,
				    unsigned long n)
{
	copy_to_calls++;
	if (fail_copy_to)
		return n;
	memcpy(to, from, n);
	return 0;
}

static void reset_hooks(void)
{
	tasks_calls = 0;
	tasks_ret = 0;
	tasks_hook_fn = NULL;
	tasks_last_cap = 0;
	memset(&tasks_last, 0, sizeof(tasks_last));
	memset(tasks_hist, 0, sizeof(tasks_hist));
	tasks_hist_n = 0;
	close_fail = 0;
	alloc_owned_ret = NULL;
	alloc_owned_calls = 0;
	alloc_owned_size = 0;
	alloc_owned_ctx = NULL;
	get_ret = NULL;
	memset(get_queue, 0, sizeof(get_queue));
	get_queue_n = 0;
	get_queue_idx = 0;
	get_calls = 0;
	get_last_id = 0;
	get_last_by_handle = false;
	get_last_reg = NULL;
	shm_put_calls = 0;
	shm_put_last = NULL;
	va_calls = 0;
	va_last_offs = 0;
	va_last_shm = NULL;
	va_ret = NULL;
	va_use_ret = 0;
	pa_calls = 0;
	pa_ret = 0;
	pa_val = 0;
	pa_use_val = 0;
	fd_calls = 0;
	fd_ret = 0;
	uuid_ret = 0;
	uuid_calls = 0;
	uuid_login = 0;
	memset(uuid_data, 0, sizeof(uuid_data));
	memset(&client_uuid_out, 0, sizeof(client_uuid_out));
	exe_ret = NULL;
	exe_last = NULL;
	fput_calls = 0;
	fput_last = NULL;
	memset(path_out, 0, sizeof(path_out));
	d_path_err_ret = NULL;
	d_path_calls = 0;
	fail_copy_from = 0;
	fail_copy_to = 0;
	copy_from_calls = 0;
	copy_to_calls = 0;
	alloc_fail_next = 0;
	hosttest_current.mm = NULL;
}

static void init_ctx(struct mitee_tee *tee, struct tee_device *dev,
		     struct tee_context *ctx, struct mitee_context *data)
{
	memset(tee, 0, sizeof(*tee));
	tee->published = true;
	memset(dev, 0, sizeof(*dev));
	dev->drvdata = tee;
	memset(ctx, 0, sizeof(*ctx));
	ctx->teedev = dev;
	memset(data, 0, sizeof(*data));
	mutex_init(&data->lock);
	INIT_LIST_HEAD(&data->sessions);
	INIT_LIST_HEAD(&data->pending);
	ctx->data = data;
}

static int core_open_calls, core_release_calls, core_ioctl_calls;
static struct inode *core_open_inode;
static struct file *core_open_file;
static struct inode *core_release_inode;
static struct file *core_release_file;
static unsigned int core_ioctl_cmd;
static unsigned long core_ioctl_arg;
static struct file *core_ioctl_file;
static long core_ioctl_ret;
static int core_open_ret = 7;
static int core_release_ret = 8;

static int test_core_open(struct inode *inode, struct file *file)
{
	core_open_calls++;
	core_open_inode = inode;
	core_open_file = file;
	return core_open_ret;
}

static int test_core_release(struct inode *inode, struct file *file)
{
	core_release_calls++;
	core_release_inode = inode;
	core_release_file = file;
	return core_release_ret;
}

static long test_core_ioctl(struct file *file, unsigned int cmd,
			    unsigned long arg)
{
	core_ioctl_calls++;
	core_ioctl_file = file;
	core_ioctl_cmd = cmd;
	core_ioctl_arg = arg;
	return core_ioctl_ret;
}

static const struct file_operations test_core_fops = {
	.open = test_core_open,
	.release = test_core_release,
	.unlocked_ioctl = test_core_ioctl,
};

static void test_get_version(void)
{
	struct mitee_tee tee = {};
	struct tee_device client = {};
	struct tee_device supp = {};
	struct tee_ioctl_version_data v;

	client.drvdata = &tee;
	supp.drvdata = &tee;
	tee.supplicant = &supp;
	memset(&v, 0, sizeof(v));
	mitee_get_version(&client, &v);
	assert(v.impl_id == 1 && v.impl_caps == 1 && v.gen_caps == 5);
	memset(&v, 0, sizeof(v));
	mitee_get_version(&supp, &v);
	assert(v.impl_id == 1 && v.impl_caps == 1 && v.gen_caps == 1);
}

static void test_device_init_and_hooks(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct inode inode = {};
	struct file file = {};
	const struct file_operations *hooked;
	const struct file_operations miss_open = {
		.release = test_core_release,
		.unlocked_ioctl = test_core_ioctl,
	};
	const struct file_operations miss_release = {
		.open = test_core_open,
		.unlocked_ioctl = test_core_ioctl,
	};
	const struct file_operations miss_ioctl = {
		.open = test_core_open,
		.release = test_core_release,
	};

	dev.drvdata = &tee;
	tee.client = &dev;
	dev.cdev.ops = NULL;
	assert(mitee_client_device_init(&tee) == -EINVAL);
	dev.cdev.ops = &miss_open;
	assert(mitee_client_device_init(&tee) == -EINVAL);
	dev.cdev.ops = &miss_release;
	assert(mitee_client_device_init(&tee) == -EINVAL);
	dev.cdev.ops = &miss_ioctl;
	assert(mitee_client_device_init(&tee) == -EINVAL);
	assert(dev.cdev.ops == &miss_ioctl);
	dev.cdev.ops = &test_core_fops;
	assert(mitee_client_device_init(&tee) == 0);
	assert(tee.client_fops == (void *)&test_core_fops);
	hooked = dev.cdev.ops;
	assert(hooked && hooked != &test_core_fops);
	assert(hooked->open && hooked->release && hooked->unlocked_ioctl);

	memset(&inode, 0, sizeof(inode));
	memset(&file, 0, sizeof(file));
	inode.i_cdev = &dev.cdev;
	core_open_calls = 0;
	assert(hooked->open(&inode, &file) == core_open_ret);
	assert(core_open_calls == 1 && core_open_inode == &inode &&
	       core_open_file == &file);

	core_release_calls = 0;
	ctx.teedev = &dev;
	file.private_data = &ctx;
	assert(hooked->release(&inode, &file) == core_release_ret);
	assert(core_release_calls == 1 && core_release_inode == &inode &&
	       core_release_file == &file);
}

static void test_client_open_release(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct mitee_context *data;
	struct mitee_session *s1, *s2;

	dev.drvdata = &tee;
	ctx.teedev = &dev;
	tee.published = false;
	assert(mitee_client_open(&ctx) == -ESHUTDOWN);
	assert(ctx.data == NULL && ctx.cap_memref_null == false);
	tee.published = true;
	alloc_fail_next = 1;
	assert(mitee_client_open(&ctx) == -ENOMEM);
	assert(ctx.data == NULL);
	assert(mitee_client_open(&ctx) == 0);
	assert(ctx.cap_memref_null == true);
	assert(ctx.data != NULL);
	data = ctx.data;
	assert(list_empty(&data->sessions));
	assert(list_empty(&data->pending));
	assert(sizeof(*data) == 80);
	assert(sizeof(struct mitee_session) == 32);
	assert(sizeof(struct mitee_pending) == 24);

	reset_hooks();
	s1 = calloc(1, sizeof(*s1));
	s2 = calloc(1, sizeof(*s2));
	assert(s1 && s2);
	s1->id = 11;
	s2->id = 22;
	list_add_tail(&s1->link, &data->sessions);
	list_add_tail(&s2->link, &data->sessions);
	mitee_client_release(&ctx);
	assert(tasks_calls == 2);
	assert(tasks_last_cap == 32);
	assert(tasks_hist_n == 2);
	assert(tasks_hist[0].cmd == 2);
	assert(tasks_hist[0].session == 11);
	assert(tasks_hist[1].cmd == 2);
	assert(tasks_hist[1].session == 22);
	assert(ctx.data == NULL);

	/* release with published disabled still frees sessions */
	assert(mitee_client_open(&ctx) == 0);
	data = ctx.data;
	tee.published = false;
	s1 = calloc(1, sizeof(*s1));
	s1->id = 33;
	list_add_tail(&s1->link, &data->sessions);
	reset_hooks();
	mitee_client_release(&ctx);
	assert(tasks_calls == 0 && ctx.data == NULL);
	/* release with no data */
	ctx.data = NULL;
	mitee_client_release(&ctx);
}

static void test_buffer_ops(void)
{
	struct mitee_tee tee = {};
	struct tee_shm shm = {};
	struct mitee_rpc_span span = {};
	char buf[0x3000];

	shm.paddr = 0x1000;
	shm.size = 0x2000;
	shm.kaddr = buf;
	reset_hooks();
	get_ret = ERR_PTR(-EINVAL);
	assert(mitee_buffer_resolve(&tee, 0x1234, 0x1000, 16, 0,
				    &span) == -EINVAL);
	assert(get_calls == 1 && get_last_reg == &tee.memory);
	assert(get_last_id == 0x1234 && get_last_by_handle == false);
	assert(shm_put_calls == 0);
	get_ret = NULL;
	assert(mitee_buffer_resolve(&tee, 0x1234, 0x1000, 16, 0,
				    &span) == -EINVAL);

	reset_hooks();
	get_ret = &shm;
	assert(mitee_buffer_resolve(&tee, 0x55, 0x1800, 0x100, 7,
				    &span) == 0);
	assert(va_calls == 1 && va_last_shm == &shm &&
	       va_last_offs == 0x800);
	assert(span.buffer == buf + 0x800 && span.capacity == 0x100 &&
	       span.pin == &shm);
	assert(shm_put_calls == 0);
	mitee_buffer_release(&tee, &span);
	assert(shm_put_calls == 1 && shm_put_last == &shm);
	assert(span.buffer == NULL && span.capacity == 0 && span.pin == NULL);

	reset_hooks();
	get_ret = &shm;
	assert(mitee_buffer_resolve(&tee, 0x55, 0x800, 16, 0,
				    &span) == -EINVAL);
	assert(shm_put_calls == 1);
	reset_hooks();
	get_ret = &shm;
	assert(mitee_buffer_resolve(&tee, 0x55, 0x2f00, 0x101, 0,
				    &span) == -EINVAL);
	assert(shm_put_calls == 1);
	reset_hooks();
	get_ret = &shm;
	va_use_ret = 1;
	va_ret = ERR_PTR(-EIO);
	assert(mitee_buffer_resolve(&tee, 0x55, 0x1000, 16, 0,
				    &span) == -EINVAL);
	assert(shm_put_calls == 1 && span.buffer == ERR_PTR(-EIO));
}

static void test_params(void)
{
	struct mitee_tee tee = {};
	struct tee_param p[4] = {};
	struct optee_msg_param m[4] = {};
	struct tee_shm shm = {};
	struct tee_shm shm_fmem = {};
	struct tee_shm q[3] = {};

	/* params_put */
	reset_hooks();
	memset(p, 0, sizeof(p));
	p[0].attr = 5;
	p[0].u.memref.shm = &shm;
	p[1].attr = 7;
	p[1].u.memref.shm = NULL;
	p[2].attr = 3;
	p[3].attr = 6;
	p[3].u.memref.shm = &shm_fmem;
	mitee_params_put(p, 4);
	assert(shm_put_calls == 2 && shm_put_last == &shm_fmem);

	/* to_params: values, empty, invalid */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0xaa, sizeof(m));
	p[0].attr = 0;
	p[1].attr = 3;
	p[1].u.value.a = 0x11;
	p[1].u.value.b = 0x22;
	p[1].u.value.c = 0x33;
	assert(mitee_to_params(&tee, m, 2, p) == 0);
	assert(m[0].attr == 0 && m[0].u.value.a == 0);
	assert(m[1].attr == 3 && m[1].u.value.a == 0x11 &&
	       m[1].u.value.b == 0x22 && m[1].u.value.c == 0x33);
	p[0].attr = 4;
	assert(mitee_to_params(&tee, m, 1, p) == -EINVAL);
	p[0].attr = 8;
	assert(mitee_to_params(&tee, m, 1, p) == -EINVAL);

	/* to_params: null memref */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	p[0].attr = 6;
	p[0].u.memref.shm_offs = 0x77;
	p[0].u.memref.size = 0x88;
	p[0].u.memref.shm = NULL;
	assert(mitee_to_params(&tee, m, 1, p) == 0);
	assert(m[0].attr == 10 && m[0].u.tmem.arg == 0 &&
	       m[0].u.tmem.size == 0x88 && m[0].u.tmem.shm_ref == 0);

	/* to_params: normal tmem conversion via tee_shm_get_pa */
	reset_hooks();
	shm.paddr = 0x4000;
	shm.size = 0x2000;
	shm.flags = 0;
	shm.offset = 0;
	memset(&m[0], 0, sizeof(m[0]));
	p[0].attr = 5;
	p[0].u.memref.shm_offs = 0x100;
	p[0].u.memref.size = 0x200;
	p[0].u.memref.shm = &shm;
	assert(mitee_to_params(&tee, m, 1, p) == 0);
	assert(pa_calls == 1);
	assert(m[0].attr == 9 && m[0].u.tmem.arg == 0x4100 &&
	       m[0].u.tmem.size == 0x200);
	assert(m[0].u.tmem.shm_ref == (u64)(unsigned long)&shm);
	p[0].u.memref.shm_offs = 0x2000;
	p[0].u.memref.size = 1;
	assert(mitee_to_params(&tee, m, 1, p) == -EINVAL);
	pa_ret = -EIO;
	p[0].u.memref.shm_offs = 0;
	p[0].u.memref.size = 1;
	assert(mitee_to_params(&tee, m, 1, p) == -EIO);

	/* to_params: fmem special path */
	reset_hooks();
	shm_fmem.paddr = 0x8000;
	shm_fmem.size = 0x40000000000ULL;
	shm_fmem.flags = 1;
	shm_fmem.offset = 0x33;
	shm_fmem.sec_world_id = 0xabcdef0123ULL;
	memset(&m[0], 0, sizeof(m[0]));
	p[0].attr = 7;
	p[0].u.memref.shm_offs = 0x123456789aULL;
	p[0].u.memref.size = 0x44;
	p[0].u.memref.shm = &shm_fmem;
	assert(mitee_to_params(&tee, m, 1, p) == 0);
	assert(pa_calls == 0);
	assert(m[0].attr == 7);
	assert(m[0].u.fmem.offs_low == 0x3456789aU);
	assert(m[0].u.fmem.offs_high == 0x12);
	assert(m[0].u.fmem.internal_offs == 0x33);
	assert(m[0].u.fmem.size == 0x44);
	assert(m[0].u.fmem.global_id == 0xabcdef0123ULL);
	shm_fmem.size = 0x1000000000000ULL;
	p[0].u.memref.shm_offs = 1ULL << 48;
	assert(mitee_to_params(&tee, m, 1, p) == -EINVAL);

	/* from_params: lookup false, values and attr mismatch */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	m[0].attr = 0;
	m[1].attr = 2;
	m[1].u.value.a = 7;
	m[1].u.value.b = 8;
	m[1].u.value.c = 9;
	p[1].attr = 2;
	assert(mitee_from_params(&tee, p, 2, m, false) == 0);
	assert(p[0].attr == 0);
	assert(p[1].attr == 2 && p[1].u.value.a == 7 &&
	       p[1].u.value.b == 8 && p[1].u.value.c == 9);
	m[1].attr = 3;
	assert(mitee_from_params(&tee, p + 1, 1, m + 1, false) == -EINVAL);
	m[0].attr = 0x100;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);

	/* from_params: tmem path, lookup false */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	shm.paddr = 0x4000;
	shm.size = 0x2000;
	shm.flags = 0;
	shm.offset = 0;
	p[0].attr = 5;
	p[0].u.memref.shm = &shm;
	m[0].attr = 9;
	m[0].u.tmem.arg = 0x4300;
	m[0].u.tmem.size = 0x180;
	m[0].u.tmem.shm_ref = (u64)(unsigned long)&shm;
	assert(mitee_from_params(&tee, p, 1, m, false) == 0);
	assert(pa_calls == 1);
	assert(p[0].attr == 5 && p[0].u.memref.shm == &shm &&
	       p[0].u.memref.shm_offs == 0x300 &&
	       p[0].u.memref.size == 0x180);
	m[0].u.tmem.shm_ref = 0xdead;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);
	m[0].u.tmem.shm_ref = (u64)(unsigned long)&shm;
	m[0].u.tmem.arg = 0x10;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);
	/* msg type mismatch: output attr 5 with flags=0 expects type 9 */
	m[0].attr = 5;
	m[0].u.fmem.offs_low = 0x100;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);
	p[0].attr = 0x105;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);

	/* from_params: fmem path, lookup false */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	shm_fmem.size = 0x300000000ULL;
	shm_fmem.flags = 1;
	shm_fmem.offset = 0x33;
	shm_fmem.sec_world_id = 0xabcdef;
	p[0].attr = 6;
	p[0].u.memref.shm = &shm_fmem;
	m[0].attr = 6;
	m[0].u.fmem.offs_low = 0x1234;
	m[0].u.fmem.offs_high = 2;
	m[0].u.fmem.internal_offs = 0x33;
	m[0].u.fmem.size = 0x99;
	m[0].u.fmem.global_id = 0xabcdef;
	assert(mitee_from_params(&tee, p, 1, m, false) == 0);
	assert(p[0].attr == 6 && p[0].u.memref.shm == &shm_fmem &&
	       p[0].u.memref.shm_offs == 0x200001234ULL &&
	       p[0].u.memref.size == 0x99);
	m[0].u.fmem.internal_offs = 0x34;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);
	m[0].u.fmem.internal_offs = 0x33;
	m[0].u.fmem.global_id = 0x1;
	assert(mitee_from_params(&tee, p, 1, m, false) == -EINVAL);
	m[0].u.fmem.global_id = 0xabcdef;
	m[0].u.fmem.size = 0x4001;
	assert(mitee_from_params(&tee, p, 1, m, false) == 0);
	assert(p[0].u.memref.size == 0x4001);

	/* from_params: lookup true, type dispatch and cleanup */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	memset(q, 0, sizeof(q));
	q[0].size = 0x1000;
	q[0].paddr = 0x4000;
	q[0].flags = 0;
	q[0].id = 0x111;
	q[1].size = 0x1000;
	q[1].flags = 1;
	q[1].offset = 0x22;
	q[1].sec_world_id = 0x555;
	m[0].attr = 9;
	m[0].u.tmem.arg = 0x4200;
	m[0].u.tmem.size = 0x100;
	m[0].u.tmem.shm_ref = 0x111;
	m[1].attr = 6;
	m[1].u.fmem.offs_low = 0x40;
	m[1].u.fmem.internal_offs = 0x22;
	m[1].u.fmem.size = 0x80;
	m[1].u.fmem.global_id = 0x555;
	get_queue[0] = &q[0];
	get_queue[1] = &q[1];
	get_queue_n = 2;
	assert(mitee_from_params(&tee, p, 2, m, true) == 0);
	assert(get_calls == 2);
	assert(get_last_by_handle == true);
	assert(p[0].attr == 5 && p[0].u.memref.shm == &q[0] &&
	       p[0].u.memref.shm_offs == 0x200 && p[0].u.memref.size == 0x100);
	assert(p[1].attr == 6 && p[1].u.memref.shm == &q[1] &&
	       p[1].u.memref.shm_offs == 0x40 && p[1].u.memref.size == 0x80);
	assert(shm_put_calls == 0);

	/* lookup true error: put current and previously acquired */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	q[0].size = 0x1000;
	q[0].paddr = 0x4000;
	q[1].size = 0x1000;
	q[1].flags = 1;
	q[1].offset = 0x22;
	q[1].sec_world_id = 0x555;
	m[0].attr = 9;
	m[0].u.tmem.arg = 0x4100;
	m[0].u.tmem.size = 0x10;
	m[0].u.tmem.shm_ref = 0x111;
	m[1].attr = 10;
	m[1].u.tmem.arg = 0x4100;
	m[1].u.tmem.size = 0x2000;
	m[1].u.tmem.shm_ref = 0x222;
	get_queue[0] = &q[0];
	get_queue[1] = &q[1];
	get_queue_n = 2;
	assert(mitee_from_params(&tee, p, 2, m, true) == -EINVAL);
	assert(shm_put_calls == 2 && shm_put_last == &q[0]);

	/* lookup true: memory_get failure cleans previous converted params */
	reset_hooks();
	memset(p, 0, sizeof(p));
	memset(m, 0, sizeof(m));
	q[0].size = 0x1000;
	q[0].paddr = 0x4000;
	m[0].attr = 9;
	m[0].u.tmem.arg = 0x4100;
	m[0].u.tmem.size = 0x10;
	m[0].u.tmem.shm_ref = 0x111;
	m[1].attr = 9;
	get_queue[0] = &q[0];
	get_queue[1] = ERR_PTR(-EINVAL);
	get_queue_n = 2;
	assert(mitee_from_params(&tee, p, 2, m, true) == -EINVAL);
	assert(shm_put_calls == 1 && shm_put_last == &q[0]);

}

static void test_open_session(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct mitee_context data = {};
	struct tee_ioctl_open_session_arg arg = {};
	struct tee_param param[2] = {};
	struct mm_struct mm = {};
	struct file exe = {};

	init_ctx(&tee, &dev, &ctx, &data);
	tasks_tee = &tee;
	arg.num_params = 5;
	assert(mitee_open_session(&ctx, &arg, param) == -EINVAL);

	/* caller path restrictions */
	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	strcpy(path_out, "/vendor/bin/foo");
	uuid_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == -EIO);
	assert(d_path_calls == 1 && fput_calls == 1 && fput_last == &exe);
	assert(exe_last == &exe && uuid_calls == 1);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	strcpy(path_out, "/vendor/binfoo");
	uuid_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == -EACCES);
	assert(uuid_calls == 0 && fput_calls == 1);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	strcpy(path_out, "/odm/bin");
	uuid_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == -EIO);
	assert(uuid_calls == 1);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	strcpy(path_out, "/apex/com.google.android.widevine/bin/hw/ta");
	uuid_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == -EIO);
	assert(uuid_calls == 1);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	strcpy(path_out, "/apex/com.google.android.widevine/bin/hwfoo");
	uuid_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == -EACCES);
	assert(uuid_calls == 0);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	strcpy(path_out, "/system/bin/foo");
	uuid_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == -EACCES);
	assert(uuid_calls == 0);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = &exe;
	d_path_err_ret = ERR_PTR(-ENOENT);
	assert(mitee_open_session(&ctx, &arg, param) == -ENOENT);
	assert(fput_calls == 1);

	reset_hooks();
	arg.num_params = 0;
	hosttest_current.mm = &mm;
	mm.exe_file = &exe;
	exe_ret = NULL;
	assert(mitee_open_session(&ctx, &arg, param) == -EACCES);
	assert(d_path_calls == 0 && fput_calls == 0);
	hosttest_current.mm = NULL;

	/* uuid error and allocation failure */
	reset_hooks();
	arg.num_params = 0;
	uuid_ret = -EINVAL;
	assert(mitee_open_session(&ctx, &arg, param) == -EINVAL);
	reset_hooks();
	arg.num_params = 0;
	alloc_fail_next = 1;
	assert(mitee_open_session(&ctx, &arg, param) == -ENOMEM);

	/* to_params error */
	reset_hooks();
	arg.num_params = 1;
	memset(param, 0, sizeof(param));
	param[0].attr = 8;
	assert(mitee_open_session(&ctx, &arg, param) == -EINVAL);
	assert(tasks_calls == 0);

	/* unpublished -> error fields */
	reset_hooks();
	arg.num_params = 0;
	tee.published = false;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	assert(arg.session == 0 && arg.ret == 0xFFFF000EU &&
	       arg.ret_origin == 2);
	assert(tasks_calls == 0 && list_empty(&data.pending));
	tee.published = true;

	/* tasks_call error -> error fields */
	reset_hooks();
	arg.num_params = 0;
	tasks_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	assert(arg.ret == 0xFFFF000EU && arg.ret_origin == 2);
	assert(tasks_calls == 1 && list_empty(&data.pending));
	assert(list_empty(&data.sessions));

}

static int open_err_reply(struct mitee_tee *tee, struct test_msg *msg,
			  size_t cap)
{
	(void)tee;
	(void)cap;
	msg->session = 0x66;
	msg->ret = 0x1234;
	msg->ret_origin = 3;
	msg->params[2].u.value.a = 0x777;
	return 0;
}

static int open_ok_reply(struct mitee_tee *tee, struct test_msg *msg,
			 size_t cap)
{
	(void)tee;
	(void)cap;
	msg->session = 0x55;
	msg->ret = 0;
	msg->ret_origin = 0;
	msg->params[2].u.value.a = 0x111;
	msg->params[2].u.value.b = 0x222;
	msg->params[2].u.value.c = 0x333;
	return 0;
}

static int open_dup_reply(struct mitee_tee *tee, struct test_msg *msg,
			  size_t cap)
{
	(void)tee;
	(void)cap;
	msg->session = 0x55;
	msg->ret = 0;
	return 0;
}

static int open_bad_param_reply(struct mitee_tee *tee, struct test_msg *msg,
				size_t cap)
{
	(void)tee;
	(void)cap;
	if (tasks_calls == 2 && close_fail)
		return -EIO;
	msg->session = 0x77;
	msg->ret = 0;
	msg->params[2].attr = 8;
	return 0;
}

static void open_session_success_cases(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct mitee_context data = {};
	struct tee_ioctl_open_session_arg arg = {};
	struct tee_param param[1] = {};
	struct mitee_session *sess, *old;
	struct test_msg *m;
	u32 i;

	init_ctx(&tee, &dev, &ctx, &data);
	tasks_tee = &tee;

	/* msg.ret != 0 path */
	reset_hooks();
	client_uuid_out.b[0] = 0xaa;
	client_uuid_out.b[8] = 0xbb;
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.num_params = 1;
	arg.cancel_id = 0x123;
	arg.clnt_login = 4;
	for (i = 0; i < 16; i++)
		arg.uuid[i] = (u8)(0x10 + i);
	param[0].attr = 1;
	param[0].u.value.a = 1;
	param[0].u.value.b = 2;
	param[0].u.value.c = 3;
	tasks_hook_fn = open_err_reply;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	m = &tasks_last;
	assert(m->cmd == 0 && m->cancel_id == 0x123 && m->num_params == 3);
	assert(m->params[0].attr == 0x101);
	assert(m->params[0].u.value.a == 0x1716151413121110ULL);
	assert(m->params[0].u.value.b == 0x1f1e1d1c1b1a1918ULL);
	assert(m->params[1].attr == 0x101);
	assert(m->params[1].u.value.a == 0x00000000000000aaULL);
	assert(m->params[1].u.value.b == 0x00000000000000bbULL);
	assert(m->params[1].u.value.c == 4);
	assert(m->params[2].attr == 1 && m->params[2].u.value.a == 1);
	assert(arg.session == 0x66 && arg.ret == 0x1234 &&
	       arg.ret_origin == 3);
	assert(param[0].attr == 1 && param[0].u.value.a == 0x777 &&
	       param[0].u.value.b == 2 && param[0].u.value.c == 3);
	assert(list_empty(&data.sessions) && list_empty(&data.pending));

	/* duplicate session id path */
	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.num_params = 1;
	param[0].attr = 1;
	old = calloc(1, sizeof(*old));
	assert(old);
	old->id = 0x55;
	list_add_tail(&old->link, &data.sessions);
	tasks_hook_fn = open_dup_reply;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	assert(arg.session == 0 && arg.ret == 0xFFFF000EU &&
	       arg.ret_origin == 2);
	assert(!list_empty(&data.sessions));
	sess = list_first_entry(&data.sessions, struct mitee_session, link);
	assert(sess == old && sess->id == 0x55);
	list_del(&old->link);
	free(old);

	/* normal success adds session with closing cleared */
	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.num_params = 1;
	param[0].attr = 1;
	tasks_hook_fn = open_ok_reply;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	assert(arg.session == 0x55 && arg.ret == 0 && arg.ret_origin == 0);
	assert(param[0].attr == 1 && param[0].u.value.a == 0x111 &&
	       param[0].u.value.b == 0x222 && param[0].u.value.c == 0x333);
	assert(!list_empty(&data.sessions));
	sess = list_first_entry(&data.sessions, struct mitee_session, link);
	assert(sess->id == 0x55 && sess->closing == false && sess->active == 0);
	list_del(&sess->link);
	free(sess);

	/* from_params failure triggers close and removes session */
	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.num_params = 1;
	param[0].attr = 1;
	tasks_hook_fn = open_bad_param_reply;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	assert(tasks_calls == 2 && tasks_hist_n == 2);
	assert(tasks_hist[1].cmd == 2 && tasks_hist[1].session == 0x77);
	assert(arg.ret == 0xFFFF000EU && arg.ret_origin == 2);
	assert(list_empty(&data.sessions));

	/* from_params failure + close failure keeps session in list */
	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.num_params = 1;
	param[0].attr = 1;
	tasks_hook_fn = open_bad_param_reply;
	close_fail = 1;
	assert(mitee_open_session(&ctx, &arg, param) == 0);
	assert(tasks_calls == 2);
	assert(arg.ret == 0xFFFF000EU);
	assert(!list_empty(&data.sessions));
	sess = list_first_entry(&data.sessions, struct mitee_session, link);
	assert(sess->id == 0x77 && sess->closing == true);
	list_del(&sess->link);
	free(sess);
}

static void test_close_session(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct mitee_context data = {};
	struct mitee_session *s1, *s2;

	init_ctx(&tee, &dev, &ctx, &data);
	tasks_tee = &tee;
	reset_hooks();
	assert(mitee_close_session(&ctx, 1) == -EINVAL);

	s1 = calloc(1, sizeof(*s1));
	s2 = calloc(1, sizeof(*s2));
	assert(s1 && s2);
	s1->id = 1;
	s1->closing = true;
	s2->id = 2;
	s2->active = 1;
	list_add_tail(&s1->link, &data.sessions);
	list_add_tail(&s2->link, &data.sessions);
	assert(mitee_close_session(&ctx, 1) == -EINVAL);
	assert(mitee_close_session(&ctx, 2) == -EBUSY);
	s1->closing = false;
	s2->active = 0;
	tee.published = false;
	assert(mitee_close_session(&ctx, 1) == -ESHUTDOWN);
	assert(s1->closing == false);
	tee.published = true;
	tasks_ret = -EIO;
	assert(mitee_close_session(&ctx, 1) == -EIO);
	assert(s1->closing == false);
	assert(!list_empty(&data.sessions));
	reset_hooks();
	tasks_ret = 0;
	assert(mitee_close_session(&ctx, 1) == 0);
	assert(tasks_calls == 1 && tasks_last.cmd == 2 &&
	       tasks_last.session == 1);
	assert(list_first_entry(&data.sessions, struct mitee_session, link) ==
	       s2);
	list_del(&s2->link);
	free(s2);
}

static int invoke_checks(struct mitee_tee *tee, struct test_msg *msg,
			 size_t cap)
{
	(void)tee;
	(void)cap;
	assert(msg->cmd == 1 && msg->func == 0x10 && msg->session == 9);
	assert(msg->cancel_id == 0x77 && msg->num_params == 1);
	assert(msg->params[0].attr == 3 && msg->params[0].u.value.a == 5);
	msg->ret = 0;
	msg->ret_origin = 0;
	msg->params[0].u.value.a = 0xaaa;
	msg->params[0].u.value.b = 0xbbb;
	msg->params[0].u.value.c = 0xccc;
	return 0;
}

static int invoke_fail_param(struct mitee_tee *tee, struct test_msg *msg,
			     size_t cap)
{
	(void)tee;
	(void)cap;
	msg->ret = 0;
	msg->params[0].attr = 8;
	return 0;
}

static void test_invoke_and_cancel(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct mitee_context data = {};
	struct mitee_session *s1;
	struct tee_ioctl_invoke_arg arg = {};
	struct tee_param param[1] = {};
	struct mitee_pending p1 = {}, p2 = {};

	init_ctx(&tee, &dev, &ctx, &data);
	tasks_tee = &tee;
	reset_hooks();
	arg.num_params = 7;
	assert(mitee_invoke(&ctx, &arg, param) == -EINVAL);

	s1 = calloc(1, sizeof(*s1));
	assert(s1);
	s1->id = 9;
	list_add_tail(&s1->link, &data.sessions);

	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	arg.func = 0x10;
	arg.session = 10;
	arg.num_params = 0;
	assert(mitee_invoke(&ctx, &arg, param) == -EINVAL);
	s1->closing = true;
	arg.session = 9;
	assert(mitee_invoke(&ctx, &arg, param) == -EINVAL);
	s1->closing = false;

	/* success */
	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.func = 0x10;
	arg.session = 9;
	arg.cancel_id = 0x77;
	arg.num_params = 1;
	param[0].attr = 3;
	param[0].u.value.a = 5;
	tasks_hook_fn = invoke_checks;
	assert(mitee_invoke(&ctx, &arg, param) == 0);
	assert(arg.ret == 0 && arg.ret_origin == 0);
	assert(param[0].attr == 3 && param[0].u.value.a == 0xaaa &&
	       param[0].u.value.b == 0xbbb && param[0].u.value.c == 0xccc);
	assert(s1->active == 0 && list_empty(&data.pending));

	/* to_params failure */
	reset_hooks();
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.session = 9;
	arg.num_params = 1;
	arg.ret = 0x5a5a;
	arg.ret_origin = 0x6b6b;
	param[0].attr = 8;
	assert(mitee_invoke(&ctx, &arg, param) == -EINVAL);
	assert(tasks_calls == 0 && s1->active == 0 &&
	       list_empty(&data.pending));
	assert(arg.ret == 0x5a5a && arg.ret_origin == 0x6b6b);

	/* unpublished */
	reset_hooks();
	tee.published = false;
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.session = 9;
	arg.num_params = 1;
	param[0].attr = 3;
	assert(mitee_invoke(&ctx, &arg, param) == 0);
	assert(arg.ret == 0xFFFF000EU && arg.ret_origin == 2);
	assert(tasks_calls == 0 && s1->active == 0 &&
	       list_empty(&data.pending));
	tee.published = true;

	/* tasks error */
	reset_hooks();
	tasks_ret = -EIO;
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.session = 9;
	arg.num_params = 1;
	param[0].attr = 3;
	assert(mitee_invoke(&ctx, &arg, param) == 0);
	assert(arg.ret == 0xFFFF000EU && arg.ret_origin == 2);
	assert(tasks_calls == 1 && s1->active == 0 &&
	       list_empty(&data.pending));

	/* from_params failure */
	reset_hooks();
	tasks_ret = 0;
	memset(&arg, 0, sizeof(arg));
	memset(param, 0, sizeof(param));
	arg.session = 9;
	arg.num_params = 1;
	param[0].attr = 3;
	tasks_hook_fn = invoke_fail_param;
	assert(mitee_invoke(&ctx, &arg, param) == 0);
	assert(arg.ret == 0xFFFF000EU && arg.ret_origin == 2);
	assert(s1->active == 0 && list_empty(&data.pending));

	/* cancel: no matching pending */
	reset_hooks();
	assert(mitee_cancel(&ctx, 1, 9) == -EINVAL);
	p1.session = 9;
	p1.cancel_id = 0x77;
	p2.session = 10;
	p2.cancel_id = 0x88;
	list_add_tail(&p1.link, &data.pending);
	list_add_tail(&p2.link, &data.pending);
	assert(mitee_cancel(&ctx, 0x77, 10) == -EINVAL);
	tee.published = false;
	assert(mitee_cancel(&ctx, 0x77, 9) == -ESHUTDOWN);
	tee.published = true;
	tasks_ret = 0x1234;
	assert(mitee_cancel(&ctx, 0x77, 9) == 0x1234);
	assert(tasks_calls == 1 && tasks_last.cmd == 3 &&
	       tasks_last.session == 9 && tasks_last.cancel_id == 0x77);
	assert(!list_empty(&data.pending));
	list_del(&p1.link);
	list_del(&p2.link);
	list_del(&s1->link);
	free(s1);
}

static void test_client_ioctl(void)
{
	struct mitee_tee tee = {};
	struct tee_device dev = {};
	struct tee_context ctx = {};
	struct file file = {};
	struct tee_ioctl_shm_alloc_data data;
	struct tee_shm shm = {};
	long ret;

	dev.drvdata = &tee;
	tee.client = &dev;
	tee.client_fops = (void *)&test_core_fops;
	ctx.teedev = &dev;
	file.private_data = &ctx;

	reset_hooks();
	core_ioctl_calls = 0;
	core_ioctl_ret = 0x99;
	ret = mitee_client_ioctl(&file, 0x1234, 0x5678);
	assert(ret == 0x99 && core_ioctl_calls == 1);
	assert(core_ioctl_file == &file && core_ioctl_cmd == 0x1234 &&
	       core_ioctl_arg == 0x5678);

	reset_hooks();
	core_ioctl_calls = 0;
	core_ioctl_ret = 0x88;
	memset(&data, 0, sizeof(data));
	fail_copy_from = 1;
	assert(mitee_client_ioctl(&file, TEE_IOC_SHM_ALLOC,
				  (unsigned long)&data) == -EFAULT);
	assert(copy_from_calls == 1 && core_ioctl_calls == 0);

	reset_hooks();
	core_ioctl_calls = 0;
	core_ioctl_ret = 0x77;
	memset(&data, 0, sizeof(data));
	data.size = 0x123;
	data.flags = 0;
	assert(mitee_client_ioctl(&file, TEE_IOC_SHM_ALLOC,
				  (unsigned long)&data) == 0x77);
	assert(core_ioctl_calls == 1 && core_ioctl_cmd == TEE_IOC_SHM_ALLOC &&
	       core_ioctl_arg == (unsigned long)&data);
	assert(alloc_owned_calls == 0);

	reset_hooks();
	alloc_owned_ret = ERR_PTR(-ENOMEM);
	memset(&data, 0, sizeof(data));
	data.size = 0x1000;
	data.flags = SHM_MAGIC;
	assert(mitee_client_ioctl(&file, TEE_IOC_SHM_ALLOC,
				  (unsigned long)&data) == -ENOMEM);
	assert(alloc_owned_calls == 1 && alloc_owned_ctx == &ctx &&
	       alloc_owned_size == 0x1000);
	assert(shm_put_calls == 0);

	/* copy_to_user failure */
	reset_hooks();
	shm.size = 0x4000;
	shm.id = 7;
	alloc_owned_ret = &shm;
	memset(&data, 0, sizeof(data));
	data.size = 0x1000;
	data.flags = SHM_MAGIC;
	fail_copy_to = 1;
	assert(mitee_client_ioctl(&file, TEE_IOC_SHM_ALLOC,
				  (unsigned long)&data) == -EFAULT);
	assert(shm_put_calls == 1 && shm_put_last == &shm);
	assert(fd_calls == 0);

	/* full success */
	reset_hooks();
	core_ioctl_calls = 0;
	shm.size = 0x4000;
	shm.id = 7;
	alloc_owned_ret = &shm;
	fd_ret = 42;
	memset(&data, 0, sizeof(data));
	data.size = 0x1000;
	data.flags = SHM_MAGIC;
	ret = mitee_client_ioctl(&file, TEE_IOC_SHM_ALLOC,
				 (unsigned long)&data);
	assert(ret == 42);
	assert(alloc_owned_calls == 1 && alloc_owned_size == 0x1000);
	assert(copy_to_calls == 1);
	assert(data.size == 0x4000 && data.flags == 0x14a && data.id == 7);
	assert(fd_calls == 1 && shm_put_calls == 1 &&
	       shm_put_last == &shm);
	assert(core_ioctl_calls == 0);
}

int main(void)
{
	reset_hooks();
	test_get_version();
	test_device_init_and_hooks();
	test_client_open_release();
	test_buffer_ops();
	test_params();
	test_open_session();
	open_session_success_cases();
	test_close_session();
	test_invoke_and_cancel();
	test_client_ioctl();
	printf("host client tests: ALL PASS\n");
	return 0;
}
