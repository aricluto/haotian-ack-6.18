#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <stddef.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/mm.h>
#include <linux/platform_device.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include "mitee_core.h"
#include "mitee_memory.h"
#include "mitee_params.h"
#include "mitee_rpc.h"
#include "mitee_shm.h"
#include "mitee_smc_notify.h"
#include "mitee_supp.h"
#include "mitee_tasks.h"
#include "mitee_tee.h"

struct task_struct hosttest_current;

/* ---------- controllable test doubles ---------- */
static struct mitee_tee core_tee;
static struct mitee_context core_ctx;
static struct tee_device client_dev;
static struct tee_device supp_dev;
static struct tee_context ctx;

static int tasks_calls, tasks_stop_calls;
static struct mitee_tasks *tasks_target;
static size_t tasks_len;
static struct mitee_core_msg tasks_msg;
static int tasks_default_ret;
static int (*tasks_hook)(struct mitee_core_msg *msg, size_t len);
static int published_at_stop;

int mitee_tasks_call(struct mitee_tasks *tasks, void *arg, size_t len)
{
	tasks_calls++;
	tasks_target = tasks;
	tasks_len = len;
	memset(&tasks_msg, 0, sizeof(tasks_msg));
	if (arg && len)
		memcpy(&tasks_msg, arg, len < sizeof(tasks_msg) ?
		       len : sizeof(tasks_msg));
	if (tasks_hook)
		return tasks_hook((struct mitee_core_msg *)arg, len);
	return tasks_default_ret;
}

int mitee_tasks_stop(struct mitee_tasks *tasks)
{
	(void)tasks;
	tasks_stop_calls++;
	published_at_stop = core_tee.published;
	return 0;
}

static int owner_calls, owner_ret;
static struct mitee_msgq_owner *owner_seen;
static union mitee_call_args *owner_args_seen;

int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args)
{
	owner_calls++;
	owner_seen = owner;
	owner_args_seen = args;
	return owner_ret;
}

static int smc_init_calls;
static mitee_call_fn smc_init_fn;
static int smc_init_fn_set;

void mitee_smc_notify_init(mitee_call_fn fn)
{
	smc_init_calls++;
	smc_init_fn = fn;
	smc_init_fn_set = 1;
}

static int supp_calls, supp_cancel_calls;
static u32 supp_ret;
static u32 supp_seen_func, supp_seen_count;
static struct tee_param *supp_seen_params;
static void (*supp_hook)(struct tee_param *params, u32 count);

u32 mitee_supp_request(struct mitee_supp *supp, u32 func, u32 count,
		       struct tee_param *params)
{
	(void)supp;
	supp_calls++;
	supp_seen_func = func;
	supp_seen_count = count;
	supp_seen_params = params;
	if (supp_hook)
		supp_hook(params, count);
	return supp_ret;
}

void mitee_supp_cancel(struct mitee_supp *supp)
{
	(void)supp;
	supp_cancel_calls++;
}

static int mem_get_calls;
static struct tee_shm *mem_get_result;
static struct mitee_shm_registry *mem_get_reg;
static u64 mem_get_id;
static bool mem_get_by_handle;
static int mem_get_check;
static u64 mem_get_expect_id;
static bool mem_get_expect_by_handle;

struct tee_shm *mitee_memory_get(struct mitee_shm_registry *reg, u64 id,
				 bool by_handle)
{
	mem_get_calls++;
	mem_get_reg = reg;
	mem_get_id = id;
	mem_get_by_handle = by_handle;
	if (IS_ERR(mem_get_result))
		return mem_get_result;
	if (!mem_get_result)
		return NULL;
	if (mem_get_check &&
	    (id != mem_get_expect_id || by_handle != mem_get_expect_by_handle))
		return ERR_PTR(-EINVAL);
	if (mem_get_result->refcount.refs > 0)
		mem_get_result->refcount.refs++;
	return mem_get_result;
}

static int dispatch_calls, dispatch_cancel_calls;
static int dispatch_ret;
static struct mitee_rpc_dispatch *dispatch_seen_rpc;
static void *dispatch_seen_arg;
static size_t dispatch_seen_len;
static struct mitee_rpc_dispatch *dispatch_cancel_seen;

int mitee_rpc_dispatch_call(struct mitee_rpc_dispatch *rpc, void *arg,
			    size_t len)
{
	dispatch_calls++;
	dispatch_seen_rpc = rpc;
	dispatch_seen_arg = arg;
	dispatch_seen_len = len;
	return dispatch_ret;
}

void mitee_rpc_dispatch_cancel(struct mitee_rpc_dispatch *rpc)
{
	dispatch_cancel_calls++;
	dispatch_cancel_seen = rpc;
}

static int shm_alloc_calls, shm_free_calls;
static u32 shm_alloc_ret, shm_free_ret;

u32 mitee_rpc_shm_alloc(struct mitee_tee *tee, void *arg)
{
	(void)tee;
	(void)arg;
	shm_alloc_calls++;
	return shm_alloc_ret;
}

u32 mitee_rpc_shm_free(struct mitee_tee *tee, void *arg)
{
	(void)tee;
	(void)arg;
	shm_free_calls++;
	return shm_free_ret;
}

static int tui_cancel_calls;
static struct mitee_tui_device *tui_cancel_seen;

void mitee_tui_device_cancel(struct mitee_tui_device *device)
{
	tui_cancel_calls++;
	tui_cancel_seen = device;
}

static int uuid_calls, uuid_ret;
static u32 uuid_login_seen;
static u8 uuid_clnt_seen[16];
static u8 uuid_result[16];

int tee_session_calc_client_uuid(uuid_t *uuid, u32 connection_method,
				 const u8 connection_data[16])
{
	uuid_calls++;
	uuid_login_seen = connection_method;
	memcpy(uuid_clnt_seen, connection_data, 16);
	if (uuid_ret)
		return uuid_ret;
	memcpy(uuid->b, uuid_result, 16);
	return 0;
}

static struct mm_struct fake_mm;
static struct file fake_file;
static struct file fake_exe;
static struct file *exe_file_result;
static int exe_file_calls, fput_calls;
static struct file *fput_seen;

struct file *get_file_rcu(struct file **f)
{
	exe_file_calls++;
	assert(f == &fake_mm.exe_file);
	return exe_file_result;
}

void fput(struct file *file)
{
	fput_calls++;
	fput_seen = file;
}

static int dpath_calls;
static const char *dpath_result;
static int dpath_errno;

char *d_path(const struct path *path, char *buf, int buflen)
{
	(void)path;
	dpath_calls++;
	if (dpath_errno)
		return ERR_PTR(dpath_errno);
	assert(dpath_result);
	assert((int)strlen(dpath_result) < buflen);
	strcpy(buf, dpath_result);
	return buf;
}

static int alloc_fail;
int hosttest_alloc_fail(void)
{
	return alloc_fail;
}

static int put_calls;
static struct tee_shm *put_seen;

void hosttest_tee_shm_put(struct tee_shm *shm)
{
	put_calls++;
	put_seen = shm;
	if (shm && shm->refcount.refs > 0)
		shm->refcount.refs--;
}

static int pa_fail;
static int pa_err;

int hosttest_tee_shm_get_pa(struct tee_shm *shm, size_t offs,
			    phys_addr_t *pa)
{
	if (pa_fail)
		return pa_err;
	if (!shm || !pa)
		return -EINVAL;
	*pa = shm->paddr + offs;
	return 0;
}

static int va_fail;
void *hosttest_tee_shm_get_va(struct tee_shm *shm, size_t offs)
{
	if (va_fail)
		return ERR_PTR(-EINVAL);
	if (!shm || !shm->kaddr)
		return ERR_PTR(-EINVAL);
	return (void *)((u8 *)shm->kaddr + offs);
}

static u8 fake_vmap_buf[0x1000];
static int vmap_calls, vunmap_calls, vmap_fail;
static struct page **vmap_seen_pages;
static unsigned int vmap_seen_count;
static unsigned long vmap_seen_flags;
static pgprot_t vmap_seen_prot;

void *vmap(struct page **pages, unsigned int count, unsigned long flags,
	   pgprot_t prot)
{
	vmap_calls++;
	vmap_seen_pages = pages;
	vmap_seen_count = count;
	vmap_seen_flags = flags;
	vmap_seen_prot = prot;
	if (vmap_fail)
		return NULL;
	return fake_vmap_buf;
}

void vunmap(const void *addr)
{
	vunmap_calls++;
	assert(addr == fake_vmap_buf);
}

static struct i2c_adapter fake_adap;
static struct i2c_algorithm fake_algo;
static int adapter_ok_nr, adapter_gets, adapter_puts;
static int adapter_get_seen_nr;
static u32 fake_functionality;
static int transfer_ret, transfer_calls;
static struct i2c_msg transfer_msg;
static struct i2c_adapter *transfer_adap;

static u32 fake_functionality_fn(struct i2c_adapter *adap)
{
	(void)adap;
	return fake_functionality;
}

struct i2c_adapter *i2c_get_adapter(int nr)
{
	adapter_gets++;
	adapter_get_seen_nr = nr;
	return nr == adapter_ok_nr ? &fake_adap : NULL;
}

void i2c_put_adapter(struct i2c_adapter *adap)
{
	adapter_puts++;
	assert(adap == &fake_adap);
}

int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
	transfer_calls++;
	transfer_adap = adap;
	if (num == 1)
		transfer_msg = msgs[0];
	return transfer_ret;
}

/* ---------- helpers ---------- */
static void free_sessions(void)
{
	struct mitee_session *s, *tmp;

	if (!core_ctx.sessions.next || core_ctx.sessions.next == &core_ctx.sessions)
		return;
	list_for_each_entry_safe(s, tmp, &core_ctx.sessions, link) {
		list_del_init(&s->link);
		kfree(s);
	}
}

static void reset_env(void)
{
	free_sessions();
	memset(&core_tee, 0, sizeof(core_tee));
	memset(&core_ctx, 0, sizeof(core_ctx));
	memset(&client_dev, 0, sizeof(client_dev));
	memset(&supp_dev, 0, sizeof(supp_dev));
	memset(&ctx, 0, sizeof(ctx));
	mutex_init(&core_ctx.lock);
	INIT_LIST_HEAD(&core_ctx.sessions);
	INIT_LIST_HEAD(&core_ctx.pending);
	client_dev.drvdata = &core_tee;
	supp_dev.drvdata = &core_tee;
	core_tee.client = &client_dev;
	core_tee.supplicant = &supp_dev;
	core_tee.published = true;
	ctx.teedev = &client_dev;
	ctx.data = &core_ctx;

	hosttest_current.mm = NULL;
	memset(&fake_mm, 0, sizeof(fake_mm));
	memset(&fake_file, 0, sizeof(fake_file));
	memset(&fake_exe, 0, sizeof(fake_exe));
	exe_file_result = NULL;
	exe_file_calls = fput_calls = 0;
	fput_seen = NULL;
	dpath_calls = 0;
	dpath_result = NULL;
	dpath_errno = 0;

	tasks_calls = tasks_stop_calls = 0;
	tasks_target = NULL;
	tasks_len = 0;
	memset(&tasks_msg, 0, sizeof(tasks_msg));
	tasks_default_ret = 0;
	tasks_hook = NULL;
	published_at_stop = -1;
	owner_calls = 0;
	owner_ret = 0;
	owner_seen = NULL;
	owner_args_seen = NULL;
	smc_init_calls = 0;
	smc_init_fn = NULL;
	smc_init_fn_set = 0;
	supp_calls = supp_cancel_calls = 0;
	supp_ret = 0;
	supp_seen_func = supp_seen_count = 0;
	supp_seen_params = NULL;
	supp_hook = NULL;
	mem_get_calls = 0;
	mem_get_result = NULL;
	mem_get_reg = NULL;
	mem_get_id = 0;
	mem_get_by_handle = false;
	mem_get_check = 0;
	dispatch_calls = dispatch_cancel_calls = 0;
	dispatch_ret = 0;
	dispatch_seen_rpc = NULL;
	dispatch_seen_arg = NULL;
	dispatch_seen_len = 0;
	dispatch_cancel_seen = NULL;
	shm_alloc_calls = shm_free_calls = 0;
	shm_alloc_ret = shm_free_ret = 0;
	tui_cancel_calls = 0;
	tui_cancel_seen = NULL;
	uuid_calls = 0;
	uuid_ret = 0;
	uuid_login_seen = 0;
	memset(uuid_clnt_seen, 0, sizeof(uuid_clnt_seen));
	memset(uuid_result, 0, sizeof(uuid_result));
	alloc_fail = 0;
	put_calls = 0;
	put_seen = NULL;
	pa_fail = 0;
	pa_err = 0;
	va_fail = 0;
	vmap_calls = vunmap_calls = 0;
	vmap_fail = 0;
	vmap_seen_pages = NULL;
	vmap_seen_count = 0;
	vmap_seen_flags = 0;
	vmap_seen_prot = 0;
	adapter_ok_nr = 5;
	adapter_gets = adapter_puts = 0;
	adapter_get_seen_nr = -1;
	fake_functionality = I2C_FUNC_I2C | I2C_FUNC_10BIT_ADDR;
	fake_adap.algo = &fake_algo;
	fake_algo.functionality = fake_functionality_fn;
	transfer_ret = 1;
	transfer_calls = 0;
	memset(&transfer_msg, 0, sizeof(transfer_msg));
	transfer_adap = NULL;
	memset(&core_tee.supp, 0, sizeof(core_tee.supp));
	memset(&core_tee.memory, 0, sizeof(core_tee.memory));
}

static struct mitee_session *add_session(u32 id, u32 active, bool closing)
{
	struct mitee_session *s = calloc(1, sizeof(*s));

	assert(s);
	s->id = id;
	s->active = active;
	s->closing = closing;
	INIT_LIST_HEAD(&s->link);
	list_add_tail(&s->link, &core_ctx.sessions);
	return s;
}

static int session_count(void)
{
	struct mitee_session *s;
	int n = 0;

	list_for_each_entry(s, &core_ctx.sessions, link)
		n++;
	return n;
}

static int pending_count(void)
{
	struct mitee_pending *p;
	int n = 0;

	list_for_each_entry(p, &core_ctx.pending, link)
		n++;
	return n;
}

/* ---------- tests ---------- */
static void test_to_params(void)
{
	struct optee_msg_param dst[4];
	struct tee_param src[4];
	struct tee_shm shm;

	reset_env();
	memset(dst, 0, sizeof(dst));
	memset(src, 0, sizeof(src));

	src[0].attr = 1;
	src[0].u.value.a = 0x1111;
	src[0].u.value.b = 0x2222;
	src[0].u.value.c = 0x3333;
	assert(mitee_to_params(&core_tee, dst, 1, src) == 0);
	assert(dst[0].attr == 1);
	assert(dst[0].u.value.a == 0x1111 &&
	       dst[0].u.value.b == 0x2222 &&
	       dst[0].u.value.c == 0x3333);

	memset(dst, 0xaa, sizeof(dst));
	memset(src, 0, sizeof(src));
	assert(mitee_to_params(&core_tee, dst, 1, src) == 0);
	assert(dst[0].attr == 0 && dst[0].u.value.a == 0 &&
	       dst[0].u.value.b == 0 && dst[0].u.value.c == 0);

	src[0].attr = 4;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EINVAL);
	src[0].attr = 8;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EINVAL);
	src[0].attr = 9;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EINVAL);

	/* memref with NULL shm becomes attr + 4, size in b */
	memset(dst, 0xaa, sizeof(dst));
	memset(src, 0, sizeof(src));
	memset(&shm, 0, sizeof(shm));
	src[0].attr = 5;
	src[0].u.memref.shm_offs = 0x10;
	src[0].u.memref.size = 0x20;
	src[0].u.memref.shm = NULL;
	assert(mitee_to_params(&core_tee, dst, 1, src) == 0);
	assert(dst[0].attr == 9);
	assert(dst[0].u.value.a == 0);
	assert(dst[0].u.value.b == 0x20);
	assert(dst[0].u.value.c == 0);

	/* non-dynamic shm: attr + 4 with pa + off and raw shm pointer */
	shm.size = 0x100;
	shm.paddr = 0x2000;
	shm.flags = 0;
	src[0].attr = 6;
	src[0].u.memref.shm_offs = 0x10;
	src[0].u.memref.size = 0x20;
	src[0].u.memref.shm = &shm;
	assert(mitee_to_params(&core_tee, dst, 1, src) == 0);
	assert(dst[0].attr == 10);
	assert(dst[0].u.value.a == 0x2010);
	assert(dst[0].u.value.b == 0x20);
	assert(dst[0].u.value.c == (u64)(unsigned long)&shm);

	src[0].u.memref.shm_offs = 0x100;
	src[0].u.memref.size = 1;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EINVAL);
	src[0].u.memref.shm_offs = 0x101;
	src[0].u.memref.size = 0;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EINVAL);

	pa_fail = 1;
	pa_err = -EIO;
	src[0].u.memref.shm_offs = 0;
	src[0].u.memref.size = 0x20;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EIO);
	pa_fail = 0;

	/* dynamic shm: attr unchanged, fmem encoding with sec_world_id */
	memset(dst, 0, sizeof(dst));
	memset(src, 0, sizeof(src));
	shm.size = ~0ULL;
	shm.flags = TEE_SHM_DYNAMIC;
	shm.offset = 0x1234;
	shm.sec_world_id = 0xdeadbeef;
	src[0].attr = 7;
	src[0].u.memref.shm_offs = 0x100000040ULL;
	src[0].u.memref.size = 0x10;
	src[0].u.memref.shm = &shm;
	assert(mitee_to_params(&core_tee, dst, 1, src) == 0);
	assert(dst[0].attr == 7);
	assert(dst[0].u.fmem.offs_low == 0x40);
	assert(dst[0].u.fmem.offs_high == 1);
	assert(dst[0].u.fmem.internal_offs == 0x1234);
	assert(dst[0].u.fmem.size == 0x10);
	assert(dst[0].u.fmem.global_id == 0xdeadbeef);

	src[0].u.memref.shm_offs = 1ULL << 48;
	assert(mitee_to_params(&core_tee, dst, 1, src) == -EINVAL);
}

static void test_get_version_and_tee_call(void)
{
	struct tee_ioctl_version_data ver;
	u8 buf[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

	reset_env();
	memset(&ver, 0, sizeof(ver));
	mitee_get_version(&client_dev, &ver);
	assert(ver.impl_id == 1 && ver.impl_caps == 1 && ver.gen_caps == 5);
	mitee_get_version(&supp_dev, &ver);
	assert(ver.impl_id == 1 && ver.impl_caps == 1 && ver.gen_caps == 1);

	core_tee.published = false;
	assert(mitee_tee_call(&core_tee, buf, sizeof(buf)) == -ESHUTDOWN);
	assert(tasks_calls == 0);

	core_tee.published = true;
	assert(mitee_tee_call(&core_tee, buf, sizeof(buf)) == 0);
	assert(tasks_calls == 1);
	assert(tasks_target == &core_tee.tasks);
	assert(tasks_len == sizeof(buf));
	assert(memcmp(&tasks_msg, buf, sizeof(buf)) == 0);

	tasks_default_ret = -EIO;
	assert(mitee_tee_call(&core_tee, buf, sizeof(buf)) == -EIO);
}

static int open_ok_hook(struct mitee_core_msg *msg, size_t len)
{
	assert(len == sizeof(struct mitee_core_msg));
	assert(msg->cmd == 0);
	msg->session = 0x1234;
	msg->ret = 0;
	msg->ret_origin = 0;
	if (msg->num_params > 2 && msg->params[2].attr == 1) {
		msg->params[2].u.value.a = 0x999;
		msg->params[2].u.value.b = 0x888;
		msg->params[2].u.value.c = 0x777;
	}
	return 0;
}

static void test_open_close_session_success(void)
{
	struct tee_ioctl_open_session_arg arg;
	struct tee_param params[2];
	int i;

	reset_env();
	for (i = 0; i < 16; i++) {
		arg.uuid[i] = 0x10 + i;
		arg.clnt_uuid[i] = 0x40 + i;
		uuid_result[i] = 0xa0 + i;
	}
	arg.clnt_login = 7;
	arg.cancel_id = 0x55;
	arg.session = 0xffffffff;
	arg.ret = 0xffffffff;
	arg.ret_origin = 0xffffffff;
	arg.num_params = 1;
	memset(params, 0, sizeof(params));
	params[0].attr = 1;
	params[0].u.value.a = 0x11;
	params[0].u.value.b = 0x22;
	params[0].u.value.c = 0x33;
	tasks_hook = open_ok_hook;

	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(uuid_calls == 1 && uuid_login_seen == 7);
	assert(memcmp(uuid_clnt_seen, arg.clnt_uuid, 16) == 0);
	assert(arg.session == 0x1234);
	assert(arg.ret == 0);
	assert(arg.ret_origin == 0);
	assert(params[0].u.value.a == 0x999 && params[0].u.value.b == 0x888 &&
	       params[0].u.value.c == 0x777);
	assert(session_count() == 1 && pending_count() == 0);
	assert(tasks_calls == 1 && tasks_len == 0xe0);
	assert(tasks_target == &core_tee.tasks);
	assert(tasks_msg.cmd == 0 && tasks_msg.func == 0);
	assert(tasks_msg.session == 0);
	assert(tasks_msg.cancel_id == 0x55);
	assert(tasks_msg.num_params == 3);
	assert(tasks_msg.params[0].attr == 0x101);
	assert(memcmp(&tasks_msg.params[0].u.value.a, arg.uuid, 16) == 0);
	assert(tasks_msg.params[1].attr == 0x101);
	assert(memcmp(&tasks_msg.params[1].u.value.a, uuid_result, 16) == 0);
	assert(tasks_msg.params[1].u.value.c == 7);
	assert(tasks_msg.params[2].attr == 1);
	assert(tasks_msg.params[2].u.value.a == 0x11);

	/* close removes the session and sends cmd 2 */
	tasks_hook = NULL;
	tasks_default_ret = 0;
	assert(mitee_close_session(&ctx, 0x1234) == 0);
	assert(tasks_calls == 2);
	assert(tasks_len == 0x20);
	assert(tasks_msg.cmd == 2);
	assert(tasks_msg.session == 0x1234);
	assert(session_count() == 0);
	assert(mitee_close_session(&ctx, 0x1234) == -EINVAL);
}


static u32 hook_session, hook_ret, hook_ret_origin;
static u64 hook_val_a;
static int hook_corrupt, hook_task_ret, hook_close_ret;

static int open_ret_hook(struct mitee_core_msg *msg, size_t len)
{
	assert(len == sizeof(*msg));
	{
		u32 idx = msg->cmd == 0 ? 2 : 0;
		msg->session = hook_session;
		msg->ret = hook_ret;
		msg->ret_origin = hook_ret_origin;
		if (hook_corrupt && msg->num_params > idx)
			msg->params[idx].attr = 9;
		else if (msg->num_params > idx &&
			 msg->params[idx].attr == 1)
			msg->params[idx].u.value.a = hook_val_a;
	}
	return hook_task_ret;
}

static int open_corrupt_close_hook(struct mitee_core_msg *msg, size_t len)
{
	if (msg->cmd == 0) {
		assert(msg->num_params > 2);
		msg->session = 0x5555;
		msg->ret = 0;
		msg->ret_origin = 0;
		msg->params[2].attr = 9;
		return hook_task_ret;
	}
	assert(msg->cmd == 2 && msg->session == 0x5555);
	return hook_close_ret;
}

static void supp_out_hook(struct tee_param *params, u32 count);

static void test_open_session_errors(void)
{
	struct tee_ioctl_open_session_arg arg;
	struct tee_param params[1];

	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));

	/* num_params bound is checked before anything else */
	arg.num_params = 5;
	assert(mitee_open_session(&ctx, &arg, params) == -EINVAL);
	assert(uuid_calls == 0 && tasks_calls == 0);

	/* execution path check */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	arg.num_params = 0;
	hosttest_current.mm = &fake_mm;
	exe_file_result = &fake_exe;
	dpath_result = "/vendor/bin/demo";
	tasks_hook = open_ok_hook;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(exe_file_calls == 1 && fput_calls == 1 && fput_seen == &fake_exe);
	assert(dpath_calls == 1 && tasks_calls == 1);
	free_sessions();

	dpath_result = "/vendor/bin";
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	free_sessions();
	dpath_result = "/odm/bin";
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	free_sessions();
	dpath_result = "/odm/bin/demo";
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	free_sessions();
	dpath_result = "/apex/com.google.android.widevine/bin/hw";
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	free_sessions();
	dpath_result = "/apex/com.google.android.widevine/bin/hw/svc";
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	free_sessions();

	tasks_calls = 0;
	uuid_calls = 0;
	dpath_result = "/vendor/binx";
	assert(mitee_open_session(&ctx, &arg, params) == -EACCES);
	assert(uuid_calls == 0 && tasks_calls == 0);
	dpath_result = "/odm/binx";
	assert(mitee_open_session(&ctx, &arg, params) == -EACCES);
	dpath_result = "/apex/com.google.android.widevine/bin/hwx";
	assert(mitee_open_session(&ctx, &arg, params) == -EACCES);
	dpath_result = "/system/bin/demo";
	assert(mitee_open_session(&ctx, &arg, params) == -EACCES);

	exe_file_result = NULL;
	assert(mitee_open_session(&ctx, &arg, params) == -EACCES);
	exe_file_result = &fake_exe;
	dpath_errno = -ENOENT;
	assert(mitee_open_session(&ctx, &arg, params) == -ENOENT);
	dpath_errno = 0;
	hosttest_current.mm = NULL;

	/* uuid calculation failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	arg.num_params = 0;
	uuid_ret = -EINVAL;
	assert(mitee_open_session(&ctx, &arg, params) == -EINVAL);
	assert(tasks_calls == 0 && session_count() == 0);

	/* session allocation failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	arg.num_params = 0;
	alloc_fail = 1;
	assert(mitee_open_session(&ctx, &arg, params) == -ENOMEM);
	alloc_fail = 0;
	assert(tasks_calls == 0 && session_count() == 0);

	/* to_params failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	arg.num_params = 1;
	params[0].attr = 4;
	assert(mitee_open_session(&ctx, &arg, params) == -EINVAL);
	assert(tasks_calls == 0 && session_count() == 0 && pending_count() == 0);

	/* unpublished is a soft failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	arg.num_params = 0;
	arg.session = 0x1111;
	arg.ret = 0x2222;
	core_tee.published = false;
	tasks_hook = open_ok_hook;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 0);
	assert(arg.session == 0 && arg.ret == 0xffff000e && arg.ret_origin == 2);
	assert(session_count() == 0 && pending_count() == 0);

	/* message batch failure is a soft failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	arg.num_params = 0;
	tasks_default_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 1);
	assert(arg.session == 0 && arg.ret == 0xffff000e && arg.ret_origin == 2);
	assert(session_count() == 0 && pending_count() == 0);

	/* msg.ret != 0 returns the secure-world values and no session */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	arg.num_params = 1;
	params[0].attr = 1;
	tasks_hook = open_ret_hook;
	hook_session = 0x77;
	hook_ret = 0xffff0001;
	hook_ret_origin = 1;
	hook_val_a = 0x4242;
	hook_corrupt = 0;
	hook_task_ret = 0;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 1);
	assert(arg.session == 0x77 && arg.ret == 0xffff0001 &&
	       arg.ret_origin == 1);
	assert(params[0].u.value.a == 0x4242);
	assert(session_count() == 0 && pending_count() == 0);

	/* msg.ret != 0 but from_params fails -> soft failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	arg.num_params = 1;
	params[0].attr = 1;
	tasks_hook = open_ret_hook;
	hook_session = 0x77;
	hook_ret = 0xffff0001;
	hook_ret_origin = 1;
	hook_corrupt = 1;
	hook_task_ret = 0;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 1);
	assert(arg.session == 0 && arg.ret == 0xffff000e &&
	       arg.ret_origin == 2);
	assert(session_count() == 0 && pending_count() == 0);

	/* duplicate session id -> soft failure */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	arg.num_params = 0;
	add_session(0x1234, 0, false);
	tasks_hook = open_ret_hook;
	hook_session = 0x1234;
	hook_ret = 0;
	hook_ret_origin = 0;
	hook_corrupt = 0;
	hook_task_ret = 0;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 1);
	assert(arg.session == 0 && arg.ret == 0xffff000e &&
	       arg.ret_origin == 2);
	assert(session_count() == 1 && pending_count() == 0);

	/* from_params fails after session insertion; cancel succeeds */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	arg.num_params = 1;
	params[0].attr = 1;
	tasks_hook = open_corrupt_close_hook;
	hook_task_ret = 0;
	hook_close_ret = 0;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 2);
	assert(tasks_msg.cmd == 2 && tasks_msg.session == 0x5555);
	assert(arg.session == 0 && arg.ret == 0xffff000e &&
	       arg.ret_origin == 2);
	assert(session_count() == 0 && pending_count() == 0);

	/* same, but cancel send fails: session stays tracked with closing=true */
	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	arg.num_params = 1;
	params[0].attr = 1;
	tasks_hook = open_corrupt_close_hook;
	hook_task_ret = 0;
	hook_close_ret = -EIO;
	assert(mitee_open_session(&ctx, &arg, params) == 0);
	assert(tasks_calls == 2);
	assert(session_count() == 1);
	{
		struct mitee_session *s =
			list_first_entry(&core_ctx.sessions, struct mitee_session,
					 link);
		assert(s->id == 0x5555 && s->closing == true);
	}
	assert(arg.session == 0 && arg.ret == 0xffff000e &&
	       arg.ret_origin == 2);
}

static void test_close_session_paths(void)
{
	struct mitee_session *s;

	reset_env();
	assert(mitee_close_session(&ctx, 0x10) == -EINVAL);

	s = add_session(0x10, 1, false);
	assert(mitee_close_session(&ctx, 0x10) == -EBUSY);
	assert(s->closing == false);
	assert(tasks_calls == 0);

	s->active = 0;
	s->closing = true;
	assert(mitee_close_session(&ctx, 0x10) == -EINVAL);
	s->closing = false;

	core_tee.published = false;
	assert(mitee_close_session(&ctx, 0x10) == -ESHUTDOWN);
	assert(s->closing == false);
	assert(session_count() == 1);
	core_tee.published = true;

	tasks_default_ret = -EIO;
	assert(mitee_close_session(&ctx, 0x10) == -EIO);
	assert(s->closing == false);
	assert(session_count() == 1);
	assert(tasks_calls == 1 && tasks_msg.cmd == 2 &&
	       tasks_msg.session == 0x10);

	tasks_default_ret = 0;
	assert(mitee_close_session(&ctx, 0x10) == 0);
	assert(session_count() == 0);
	assert(tasks_calls == 2);
}

static int invoke_ok_hook(struct mitee_core_msg *msg, size_t len)
{
	struct mitee_pending *p;

	assert(len == sizeof(*msg));
	assert(msg->cmd == 1);
	assert(session_count() == 1);
	/* pending entry must be linked while the request is in flight */
	assert(pending_count() == 1);
	p = list_first_entry(&core_ctx.pending, struct mitee_pending, link);
	assert(p->session == 0x22 && p->cancel_id == 0x77);
	{
		struct mitee_session *s =
			list_first_entry(&core_ctx.sessions, struct mitee_session,
					 link);
		assert(s->active == 1);
	}
	msg->ret = 0x10;
	msg->ret_origin = 4;
	if (msg->num_params > 0 && msg->params[0].attr == 1) {
		msg->params[0].u.value.a = 0xaa;
		msg->params[0].u.value.b = 0xbb;
		msg->params[0].u.value.c = 0xcc;
	}
	return 0;
}

static void test_invoke_paths(void)
{
	struct tee_ioctl_invoke_arg arg;
	struct tee_param params[2];
	struct tee_shm shm;

	reset_env();
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	add_session(0x22, 0, false);

	arg.session = 0x22;
	arg.func = 0xabcd;
	arg.cancel_id = 0x77;
	arg.num_params = 7;
	assert(mitee_invoke(&ctx, &arg, params) == -EINVAL);
	assert(tasks_calls == 0);

	arg.num_params = 0;
	arg.session = 0x99;
	assert(mitee_invoke(&ctx, &arg, params) == -EINVAL);
	assert(tasks_calls == 0 && pending_count() == 0);

	arg.session = 0x22;
	{
		struct mitee_session *s =
			list_first_entry(&core_ctx.sessions, struct mitee_session,
					 link);
		s->closing = true;
		assert(mitee_invoke(&ctx, &arg, params) == -EINVAL);
		s->closing = false;
	}

	/* to_params failure removes pending and restores active count */
	arg.num_params = 1;
	arg.ret = 0x1111;
	arg.ret_origin = 0x2222;
	params[0].attr = 4;
	assert(mitee_invoke(&ctx, &arg, params) == -EINVAL);
	assert(arg.ret == 0x1111 && arg.ret_origin == 0x2222);
	assert(pending_count() == 0);
	{
		struct mitee_session *s =
			list_first_entry(&core_ctx.sessions, struct mitee_session,
					 link);
		assert(s->active == 0);
	}

	/* success with a value param and a non-dynamic memref param */
	reset_env();
	add_session(0x22, 0, false);
	memset(&shm, 0, sizeof(shm));
	shm.size = 0x100;
	shm.paddr = 0x1000;
	shm.flags = 0;
	memset(&arg, 0, sizeof(arg));
	arg.func = 0xabcd;
	arg.session = 0x22;
	arg.cancel_id = 0x77;
	arg.num_params = 2;
	memset(params, 0, sizeof(params));
	params[0].attr = 1;
	params[0].u.value.a = 1;
	params[0].u.value.b = 2;
	params[0].u.value.c = 3;
	params[1].attr = 5;
	params[1].u.memref.shm_offs = 0x10;
	params[1].u.memref.size = 0x20;
	params[1].u.memref.shm = &shm;
	tasks_hook = invoke_ok_hook;
	assert(mitee_invoke(&ctx, &arg, params) == 0);
	assert(tasks_calls == 1 && tasks_len == 0xe0);
	assert(tasks_msg.cmd == 1 && tasks_msg.func == 0xabcd &&
	       tasks_msg.session == 0x22 && tasks_msg.cancel_id == 0x77 &&
	       tasks_msg.num_params == 2);
	assert(tasks_msg.params[0].attr == 1);
	assert(tasks_msg.params[0].u.value.a == 1);
	assert(tasks_msg.params[1].attr == 9);
	assert(tasks_msg.params[1].u.value.a == 0x1010);
	assert(tasks_msg.params[1].u.value.b == 0x20);
	assert(tasks_msg.params[1].u.value.c == (u64)(unsigned long)&shm);
	assert(arg.ret == 0x10 && arg.ret_origin == 4);
	assert(params[0].u.value.a == 0xaa && params[0].u.value.b == 0xbb &&
	       params[0].u.value.c == 0xcc);
	assert(params[1].attr == 5 && params[1].u.memref.shm_offs == 0x10 &&
	       params[1].u.memref.size == 0x20 &&
	       params[1].u.memref.shm == &shm);
	assert(pending_count() == 0);
	{
		struct mitee_session *s =
			list_first_entry(&core_ctx.sessions, struct mitee_session,
					 link);
		assert(s->active == 0);
	}

	/* batch failure -> soft error in arg, return 0 */
	reset_env();
	add_session(0x22, 0, false);
	memset(&arg, 0, sizeof(arg));
	arg.session = 0x22;
	arg.num_params = 0;
	tasks_default_ret = -EIO;
	assert(mitee_invoke(&ctx, &arg, params) == 0);
	assert(arg.ret == 0xffff000e && arg.ret_origin == 2);
	assert(pending_count() == 0);
	{
		struct mitee_session *s =
			list_first_entry(&core_ctx.sessions, struct mitee_session,
					 link);
		assert(s->active == 0);
	}

	/* unpublished does not call tasks */
	reset_env();
	add_session(0x22, 0, false);
	memset(&arg, 0, sizeof(arg));
	arg.session = 0x22;
	arg.num_params = 0;
	core_tee.published = false;
	assert(mitee_invoke(&ctx, &arg, params) == 0);
	assert(tasks_calls == 0);
	assert(arg.ret == 0xffff000e && arg.ret_origin == 2);

	/* from_params failure after task call -> soft error */
	reset_env();
	add_session(0x22, 0, false);
	memset(&arg, 0, sizeof(arg));
	memset(params, 0, sizeof(params));
	arg.session = 0x22;
	arg.num_params = 1;
	params[0].attr = 1;
	tasks_hook = open_ret_hook;
	hook_session = 0x22;
	hook_ret = 0;
	hook_ret_origin = 0;
	hook_corrupt = 1;
	hook_task_ret = 0;
	assert(mitee_invoke(&ctx, &arg, params) == 0);
	assert(tasks_calls == 1);
	assert(arg.ret == 0xffff000e && arg.ret_origin == 2);
	assert(pending_count() == 0);
}

static void test_cancel_paths(void)
{
	struct mitee_pending pending;
	

	reset_env();
	memset(&pending, 0, sizeof(pending));
	pending.session = 0x22;
	pending.cancel_id = 0x77;
	INIT_LIST_HEAD(&pending.link);
	list_add_tail(&pending.link, &core_ctx.pending);

	assert(mitee_cancel(&ctx, 0x78, 0x22) == -EINVAL);
	assert(mitee_cancel(&ctx, 0x77, 0x23) == -EINVAL);
	assert(tasks_calls == 0);

	core_tee.published = false;
	assert(mitee_cancel(&ctx, 0x77, 0x22) == -ESHUTDOWN);
	assert(tasks_calls == 0);
	core_tee.published = true;

	tasks_default_ret = 0;
	assert(mitee_cancel(&ctx, 0x77, 0x22) == 0);
	assert(tasks_calls == 1 && tasks_len == 0x20);
	assert(tasks_msg.cmd == 3);
	assert(tasks_msg.session == 0x22);
	assert(tasks_msg.cancel_id == 0x77);

	list_del_init(&pending.link);


}

static void test_tee_rpc(void)
{
	struct mitee_core_msg msg;
	struct optee_msg_arg *arg = (struct optee_msg_arg *)(void *)&msg;
	struct tee_shm shm;
	u8 kbuf[0x100];

	reset_env();
	memset(&msg, 0, sizeof(msg));
	assert(mitee_tee_rpc(&core_tee, NULL, 32) == -EINVAL);
	assert(mitee_tee_rpc(&core_tee, arg, 31) == -EINVAL);
	msg.num_params = 7;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == -EINVAL);
	msg.num_params = 1;
	assert(mitee_tee_rpc(&core_tee, arg, 63) == -EINVAL);

	/* dispatch commands 3, 4 and 90 */
	memset(&msg, 0, sizeof(msg));
	msg.cmd = 3;
	msg.num_params = 0;
	dispatch_ret = 0;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret_origin == 2);
	assert(dispatch_calls == 1 && dispatch_seen_rpc == &core_tee.rpc &&
	       dispatch_seen_arg == arg && dispatch_seen_len == 32);
	msg.cmd = 4;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	msg.cmd = 90;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(dispatch_calls == 3);
	dispatch_ret = -EIO;
	msg.cmd = 3;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == -EIO);

	/* shm alloc/free and unsupported/i2c commands */
	memset(&msg, 0, sizeof(msg));
	msg.cmd = 6;
	msg.num_params = 0;
	shm_alloc_ret = 0x42;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret == 0x42 && shm_alloc_calls == 1);
	msg.cmd = 7;
	shm_free_ret = 0x55;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret == 0x55 && shm_free_calls == 1);
	msg.cmd = 20;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret == 0xffff000a);
	msg.cmd = 21;
	msg.num_params = 0;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret == 0xffff0006);

	/* cancelled short-circuit */
	core_tee.rpc_cancelled = true;
	msg.cmd = 3;
	msg.ret = 0;
	dispatch_calls = 0;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret == 0xffff000e && msg.ret_origin == 2);
	assert(dispatch_calls == 0);
	core_tee.rpc_cancelled = false;

	/* command 5 shape validation and timeout semantics */
	memset(&msg, 0, sizeof(msg));
	msg.cmd = 5;
	msg.num_params = 0;
	assert(mitee_tee_rpc(&core_tee, arg, 32) == 0);
	assert(msg.ret == 0xffff0006);
	msg.num_params = 1;
	msg.params[0].attr = 2;
	assert(mitee_tee_rpc(&core_tee, arg, 64) == 0);
	assert(msg.ret == 0xffff0006);
	msg.params[0].attr = 1;
	msg.params[0].u.value.a = 1ULL << 32;
	assert(mitee_tee_rpc(&core_tee, arg, 64) == 0);
	assert(msg.ret == 0xffff0006);
	msg.params[0].u.value.a = 0;
	assert(mitee_tee_rpc(&core_tee, arg, 64) == 0);
	assert(msg.ret == 0);
	msg.params[0].u.value.a = 5;
	assert(mitee_tee_rpc(&core_tee, arg, 64) == 0);
	assert(msg.ret == 0);
	core_tee.rpc_cancelled = true;
	msg.params[0].u.value.a = 5;
	assert(mitee_tee_rpc(&core_tee, arg, 64) == 0);
	assert(msg.ret == 0xffff000e);
	core_tee.rpc_cancelled = false;

	/* default supplicant path with value + memref output copy-back */
	reset_env();
	memset(&shm, 0, sizeof(shm));
	memset(kbuf, 0, sizeof(kbuf));
	shm.size = 0x100;
	shm.paddr = 0x1000;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.refcount.refs = 1;
	memset(&msg, 0, sizeof(msg));
	msg.cmd = 1;
	msg.num_params = 2;
	msg.params[0].attr = 2;
	msg.params[0].u.value.a = 1;
	msg.params[0].u.value.b = 2;
	msg.params[0].u.value.c = 3;
	msg.params[1].attr = 10;
	msg.params[1].u.value.a = 0x1010;
	msg.params[1].u.value.b = 0x20;
	msg.params[1].u.value.c = (u64)(unsigned long)&shm;
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = (u64)(unsigned long)&shm;
	mem_get_expect_by_handle = false;
	supp_ret = 0xabcd;
	supp_hook = supp_out_hook;
	assert(mitee_tee_rpc(&core_tee, arg, sizeof(msg)) == 0);
	assert(supp_calls == 1 && supp_seen_func == 1 && supp_seen_count == 2);
	assert(mem_get_calls == 1 && !mem_get_by_handle &&
	       mem_get_id == (u64)(unsigned long)&shm);
	assert(msg.ret == 0xabcd);
	assert(msg.params[0].u.value.a == 0x1111 &&
	       msg.params[0].u.value.b == 0x2222 &&
	       msg.params[0].u.value.c == 0x3333);
	assert(msg.params[1].u.fmem.size == 0x30);
	assert(put_calls == 1 && put_seen == &shm);
	assert(shm.refcount.refs == 1);

	/* from_params failure in supp path */
	reset_env();
	memset(&msg, 0, sizeof(msg));
	msg.cmd = 1;
	msg.num_params = 1;
	msg.params[0].attr = 4;
	assert(mitee_tee_rpc(&core_tee, arg, sizeof(msg)) == 0);
	assert(msg.ret == 0xffff0006);
	assert(supp_calls == 0);

	/* rpc cancel propagates to supp/tui/rpc */
	reset_env();
	core_tee.tui = NULL;
	mitee_tee_rpc_cancel(&core_tee);
	assert(core_tee.rpc_cancelled == true);
	assert(supp_cancel_calls == 1 && tui_cancel_calls == 0 &&
	       dispatch_cancel_calls == 1 &&
	       dispatch_cancel_seen == &core_tee.rpc);
	core_tee.tui = (void *)0x1234;
	mitee_tee_rpc_cancel(&core_tee);
	assert(tui_cancel_calls == 1 &&
	       tui_cancel_seen == (struct mitee_tui_device *)0x1234);
}

static void i2c_arg_setup(struct mitee_core_msg *m, struct tee_shm *shm,
			  u64 handle, u64 off, u64 len, u64 addr, u64 nr,
			  u64 read_flag, u64 tenbit)
{
	memset(m, 0, sizeof(*m));
	m->num_params = 4;
	m->params[0].attr = 1;
	m->params[0].u.value.a = read_flag;
	m->params[0].u.value.b = nr;
	m->params[0].u.value.c = addr;
	m->params[1].attr = 1;
	m->params[1].u.value.a = tenbit;
	m->params[2].attr = 7;
	m->params[2].u.fmem.offs_low = (u32)off;
	m->params[2].u.fmem.offs_high = (u16)(off >> 32);
	m->params[2].u.fmem.internal_offs = (u16)shm->offset;
	m->params[2].u.fmem.size = len;
	m->params[2].u.fmem.global_id = handle;
	m->params[3].attr = 2;
}

static void test_rpc_i2c(void)
{
	struct mitee_core_msg msg;
	struct optee_msg_arg *arg = (struct optee_msg_arg *)(void *)&msg;
	struct tee_shm shm;
	u8 kbuf[0x200];

	reset_env();
	memset(&shm, 0, sizeof(shm));
	memset(kbuf, 0, sizeof(kbuf));
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.kaddr = kbuf;
	shm.offset = 0;
	shm.flags = 0;
	shm.refcount.refs = 1;
	i2c_arg_setup(&msg, &shm, 0x42, 0x10, 0x20, 0x50, 5, 0, 0);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0);
	assert(transfer_calls == 1 && transfer_adap == &fake_adap);
	assert(transfer_msg.addr == 0x50 && transfer_msg.len == 0x20 &&
	       transfer_msg.flags == I2C_M_RD &&
	       transfer_msg.buf == (void *)(kbuf + 0x10));
	assert(msg.params[3].u.value.a == 0x20 &&
	       msg.params[3].u.value.b == 0 && msg.params[3].u.value.c == 0);
	assert(adapter_gets == 1 && adapter_get_seen_nr == 5 &&
	       adapter_puts == 1);
	assert(put_calls == 1 && put_seen == &shm);
	assert(shm.refcount.refs == 1);

	/* write + 10-bit address */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.offset = 0;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x3ff, 5, 1, 1);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0);
	assert(transfer_msg.addr == 0x3ff && transfer_msg.len == 0x20 &&
	       transfer_msg.flags == I2C_M_TEN);

	/* 10-bit unsupported -> 0xffff000a */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.offset = 0;
	adapter_ok_nr = 5;
	fake_functionality = I2C_FUNC_I2C;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x3ff, 5, 0, 1);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff000a);
	assert(adapter_gets == 1 && adapter_puts == 1);
	assert(transfer_calls == 0 && put_calls == 1);

	/* adapter missing -> 0xffff000a, no put_adapter */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.offset = 0;
	adapter_ok_nr = 6;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x50, 5, 0, 0);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff000a);
	assert(adapter_gets == 1 && adapter_puts == 0 && put_calls == 1);

	/* dynamic shm vmap path */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = NULL;
	shm.flags = TEE_SHM_DYNAMIC;
	shm.size = 0x2000;
	shm.paddr = 0x120000;
	shm.offset = 0x100;
	shm.pages = (struct page **)(unsigned long)0x1000;
	shm.num_pages = 3;
	i2c_arg_setup(&msg, &shm, 0x42, 0x20, 0x80, 0x50, 5, 0, 0);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0);
	assert(vmap_calls == 1 && vunmap_calls == 1);
	assert(vmap_seen_pages == shm.pages && vmap_seen_count == 3);
	assert(vmap_seen_flags == VM_MAP && vmap_seen_prot == PAGE_KERNEL);
	assert(transfer_msg.buf == (void *)(fake_vmap_buf + 0x120));
	assert(put_calls == 1);

	/* vmap failure -> 0xffff000c */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = NULL;
	shm.flags = TEE_SHM_DYNAMIC;
	shm.size = 0x2000;
	shm.paddr = 0x120000;
	shm.offset = 0x100;
	shm.pages = (struct page **)(unsigned long)0x1000;
	shm.num_pages = 3;
	vmap_fail = 1;
	i2c_arg_setup(&msg, &shm, 0x42, 0x20, 0x80, 0x50, 5, 0, 0);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff000c);
	assert(vmap_calls == 1 && vunmap_calls == 0 &&
	       adapter_puts == 1 && put_calls == 1);

	/* tee_shm_get_va failure -> 0xffff0006 */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.offset = 0;
	va_fail = 1;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x50, 5, 0, 0);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	assert(adapter_puts == 1 && transfer_calls == 0 && put_calls == 1);

	/* transfer failure -> 0xffff000e, outputs zero */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.offset = 0;
	transfer_ret = 0;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x50, 5, 0, 0);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff000e);
	assert(msg.params[3].u.value.a == 0 &&
	       msg.params[3].u.value.b == 0 && msg.params[3].u.value.c == 0);

	/* shape and parameter validation */
	reset_env();
	shm.refcount.refs = 1;
	shm.kaddr = kbuf;
	shm.flags = 0;
	shm.size = 0x1000;
	shm.paddr = 0x120000;
	shm.offset = 0;
	memset(&msg, 0, sizeof(msg));
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	mem_get_result = &shm;
	mem_get_check = 1;
	mem_get_expect_id = 0x42;
	mem_get_expect_by_handle = true;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 128, 5, 0, 0);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 1024, 5, 0, 1);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x10000, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x50, 5, 2, 0);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x50, 5, 0, 2);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	{
		struct mitee_core_msg bad;

		memset(&bad, 0, sizeof(bad));
		bad.num_params = 4;
		bad.params[0].attr = 1;
		bad.params[1].attr = 1;
		bad.params[2].attr = 7;
		bad.params[3].attr = 2;
		bad.params[0].u.value.a = 0;
		bad.params[0].u.value.b = 0x80000000ULL;
		bad.params[0].u.value.c = 0x50;
		memcpy(&msg, &bad, sizeof(bad));
		assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
	}
	/* NULL shm from memory_get */
	reset_env();
	shm.refcount.refs = 1;
	mem_get_result = NULL;
	i2c_arg_setup(&msg, &shm, 0x42, 0, 0x20, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&core_tee, arg) == 0xffff0006);
}

static void supp_out_hook(struct tee_param *params, u32 count)
{
	if (count > 0) {
		params[0].u.value.a = 0x1111;
		params[0].u.value.b = 0x2222;
		params[0].u.value.c = 0x3333;
	}
	if (count > 1)
		params[1].u.memref.size = 0x30;
}

int main(void)
{
	assert(offsetof(struct mitee_core_msg, params) == 32);
	assert(sizeof(struct mitee_core_msg) == 0xe0);
	assert(sizeof(struct mitee_session) == 32);
	assert(sizeof(struct mitee_pending) == 24);
	assert(sizeof(struct mitee_context) == 80);

	test_to_params();
	test_get_version_and_tee_call();
	test_open_close_session_success();
	test_open_session_errors();
	test_close_session_paths();
	test_invoke_paths();
	test_cancel_paths();
	test_tee_rpc();
	test_rpc_i2c();

	printf("host core tests: ALL PASS\n");
	return 0;
}
