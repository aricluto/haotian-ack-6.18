#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdint.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/poll.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/module.h>
#include "mitee_tui.h"
#include "mitee_tee.h"

/* --- fake kernel behavior hooks --- */

static int copy_fail_from, copy_fail_to;
unsigned long hosttest_copy_from_user(void *to, const void *from,
				      unsigned long n)
{
	if (copy_fail_from)
		return n;
	memcpy(to, from, n);
	return 0;
}

unsigned long hosttest_copy_to_user(void *to, const void *from,
				    unsigned long n)
{
	if (copy_fail_to)
		return n;
	memcpy(to, from, n);
	return 0;
}

struct file *hosttest_anon_inode_getfile(const char *name,
					 const struct file_operations *fops,
					 void *priv, int flags);
static int anon_fail;
static int anon_calls;
static const char *anon_name;
static const struct file_operations *anon_fops;
static void *anon_priv;
static int anon_flags;

struct file *hosttest_anon_inode_getfile(const char *name,
					 const struct file_operations *fops,
					 void *priv, int flags)
{
	struct file *file;

	anon_calls++;
	anon_name = name;
	anon_fops = fops;
	anon_priv = priv;
	anon_flags = flags;
	if (anon_fail)
		return ERR_PTR(-ENOMEM);
	file = calloc(1, sizeof(*file));
	assert(file);
	file->f_op = fops;
	file->private_data = priv;
	file->f_name = name;
	file->f_flags = flags;
	return file;
}

void fput(struct file *file);
void fput(struct file *file)
{
	if (!file)
		return;
	if (file->f_op && file->f_op->release)
		file->f_op->release(NULL, file);
	free(file);
}

static int unused_fd_fail;
static int next_fd = 41;
static int last_get_fd_flags;
static int put_fd_calls, last_put_fd;
static int install_calls, last_install_fd;
static struct file *installed_file;

int hosttest_get_unused_fd_flags(unsigned flags);
int hosttest_get_unused_fd_flags(unsigned flags)
{
	last_get_fd_flags = (int)flags;
	if (unused_fd_fail)
		return -ENOMEM;
	return next_fd++;
}

void hosttest_put_unused_fd(unsigned int fd);
void hosttest_put_unused_fd(unsigned int fd)
{
	put_fd_calls++;
	last_put_fd = (int)fd;
}

void hosttest_fd_install(unsigned int fd, struct file *file);
void hosttest_fd_install(unsigned int fd, struct file *file)
{
	install_calls++;
	last_install_fd = (int)fd;
	installed_file = file;
}

static int class_create_calls, class_destroy_calls, class_fail;
struct class *hosttest_class_create(const char *name);
struct class *hosttest_class_create(const char *name)
{
	(void)name;
	class_create_calls++;
	if (class_fail)
		return ERR_PTR(-ENOMEM);
	return calloc(1, sizeof(struct class));
}

void hosttest_class_destroy(const struct class *cls);
void hosttest_class_destroy(const struct class *cls)
{
	class_destroy_calls++;
	free((void *)cls);
}

static int chrdev_alloc_calls, chrdev_unreg_calls, chrdev_fail;
int hosttest_alloc_chrdev_region(dev_t *dev, unsigned baseminor,
				 unsigned count, const char *name);
int hosttest_alloc_chrdev_region(dev_t *dev, unsigned baseminor,
				 unsigned count, const char *name)
{
	(void)count;
	(void)name;
	chrdev_alloc_calls++;
	if (chrdev_fail)
		return -EIO;
	*dev = ((dev_t)(200 + chrdev_alloc_calls) << 8) | baseminor;
	return 0;
}

void hosttest_unregister_chrdev_region(dev_t from, unsigned count);
void hosttest_unregister_chrdev_region(dev_t from, unsigned count)
{
	(void)from;
	(void)count;
	chrdev_unreg_calls++;
}

static int cdev_add_calls, cdev_del_calls, cdev_add_fail_at;
int hosttest_cdev_device_add(struct cdev *cdev, struct device *dev);
int hosttest_cdev_device_add(struct cdev *cdev, struct device *dev)
{
	(void)cdev;
	(void)dev;
	cdev_add_calls++;
	if (cdev_add_fail_at && cdev_add_calls == cdev_add_fail_at)
		return -EIO;
	return 0;
}

void hosttest_cdev_device_del(struct cdev *cdev, struct device *dev);
void hosttest_cdev_device_del(struct cdev *cdev, struct device *dev)
{
	(void)cdev;
	(void)dev;
	cdev_del_calls++;
}

static int vmalloc_fail;
static size_t vmalloc_last_size;
void *hosttest_vmalloc_user(size_t s);
void *hosttest_vmalloc_user(size_t s)
{
	vmalloc_last_size = s;
	if (vmalloc_fail)
		return NULL;
	return calloc(1, s);
}

static int remap_calls, remap_ret;
static struct vm_area_struct *remap_vma;
static void *remap_addr;
static unsigned long remap_pgoff;
int hosttest_remap_vmalloc_range(struct vm_area_struct *vma, void *addr,
				 unsigned long pgoff);
int hosttest_remap_vmalloc_range(struct vm_area_struct *vma, void *addr,
				 unsigned long pgoff)
{
	remap_calls++;
	remap_vma = vma;
	remap_addr = addr;
	remap_pgoff = pgoff;
	return remap_ret;
}

static wait_queue_head_t *seen_wq;
static void poll_qproc(struct file *f, wait_queue_head_t *wq,
		       struct poll_table_struct *pt)
{
	(void)f;
	(void)pt;
	seen_wq = wq;
}

/* --- fake external mittel functions --- */

static int rpc_reg_calls, rpc_reg_ret;
static struct mitee_rpc_dispatch *rpc_reg_rpc;
static u32 rpc_reg_module, rpc_reg_op;
static mitee_rpc_context_fn rpc_reg_cb;
static void *rpc_reg_data;
static int rpc_unreg_calls, rpc_unreg_ret;
static u32 rpc_unreg_module, rpc_unreg_op;

int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc,
					u32 module, u32 op,
					mitee_rpc_context_fn callback,
					void *data);
int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc,
					u32 module, u32 op,
					mitee_rpc_context_fn callback,
					void *data)
{
	rpc_reg_calls++;
	rpc_reg_rpc = rpc;
	rpc_reg_module = module;
	rpc_reg_op = op;
	rpc_reg_cb = callback;
	rpc_reg_data = data;
	return rpc_reg_ret;
}

int mitee_rpc_callback_unregister(struct mitee_rpc_dispatch *rpc,
				  u32 module, u32 op);
int mitee_rpc_callback_unregister(struct mitee_rpc_dispatch *rpc,
				  u32 module, u32 op)
{
	(void)rpc;
	rpc_unreg_calls++;
	rpc_unreg_module = module;
	rpc_unreg_op = op;
	return rpc_unreg_ret;
}

static int owner_call_calls, owner_call_ret;
static struct mitee_msgq_owner *owner_call_owner;
static u64 owner_call_keys[5];
static u32 owner_call_reply0;
static u64 owner_call_reply1;

int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args);
int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args)
{
	int i;

	owner_call_calls++;
	owner_call_owner = owner;
	for (i = 0; i < 5; i++)
		owner_call_keys[i] = args->keys[i];
	if (owner_call_ret)
		return owner_call_ret;
	args->keys[0] = owner_call_reply0;
	args->keys[1] = owner_call_reply1;
	return 0;
}

/* --- request wait hook --- */

enum wait_mode {
	WAIT_NONE = 0,
	WAIT_ACK,
	WAIT_ACK_VE1,
	WAIT_ACK_VE2,
	WAIT_TIMEOUT,
};

static enum wait_mode wait_mode;
static unsigned long wait_last_timeout;
static u32 wait_font_id;
static u64 wait_font_size;
static u32 wait_max_width = 1920, wait_max_cycles = 1080, wait_max_dpi = 420;

unsigned long hosttest_wait_for_completion_timeout(struct completion *c,
						   unsigned long timeout);
unsigned long hosttest_wait_for_completion_timeout(struct completion *c,
						   unsigned long timeout)
{
	struct mitee_tui *tui =
		container_of(c, struct mitee_tui, response_ready);
	struct mitee_tui_response resp = {};

	wait_last_timeout = timeout;
	if (wait_mode == WAIT_TIMEOUT || wait_mode == WAIT_NONE)
		return 0;
	resp.id = tui->id;
	if (wait_mode == WAIT_ACK_VE1)
		resp.ve = 1;
	else if (wait_mode == WAIT_ACK_VE2)
		resp.ve = 2;
	if (tui->id == 1) {
		resp.data.maximum.width = wait_max_width;
		resp.data.maximum.N1_CONS = wait_max_cycles;
		resp.data.maximum.dpi = wait_max_dpi;
	} else if (tui->id == 4) {
		resp.data.font.id = (__s32)wait_font_id;
		resp.data.font.size = wait_font_size;
	}
	assert(mitee_tui_ack(tui, &resp) == 0);
	return 1;
}

static void reset_hooks(void)
{
	copy_fail_from = copy_fail_to = 0;
	anon_fail = anon_calls = 0;
	anon_name = NULL;
	anon_fops = NULL;
	anon_priv = NULL;
	anon_flags = 0;
	unused_fd_fail = 0;
	next_fd = 41;
	last_get_fd_flags = 0;
	put_fd_calls = last_put_fd = 0;
	install_calls = last_install_fd = 0;
	installed_file = NULL;
	class_create_calls = class_destroy_calls = class_fail = 0;
	chrdev_alloc_calls = chrdev_unreg_calls = chrdev_fail = 0;
	cdev_add_calls = cdev_del_calls = cdev_add_fail_at = 0;
	vmalloc_fail = 0;
	vmalloc_last_size = 0;
	remap_calls = 0;
	remap_ret = 0;
	remap_vma = NULL;
	remap_addr = NULL;
	remap_pgoff = 0;
	rpc_reg_calls = rpc_reg_ret = 0;
	rpc_reg_rpc = NULL;
	rpc_reg_module = rpc_reg_op = 0;
	rpc_reg_cb = NULL;
	rpc_reg_data = NULL;
	rpc_unreg_calls = rpc_unreg_ret = 0;
	rpc_unreg_module = rpc_unreg_op = 0;
	owner_call_calls = 0;
	owner_call_ret = 0;
	owner_call_owner = NULL;
	memset(owner_call_keys, 0, sizeof(owner_call_keys));
	owner_call_reply0 = 0;
	owner_call_reply1 = 0;
	wait_mode = WAIT_NONE;
	wait_last_timeout = 0;
	wait_font_id = 0;
	wait_font_size = 0;
	seen_wq = NULL;
}

/* --- tests --- */

static void test_shm(void)
{
	struct mitee_tui_shm_pool pool;
	struct mitee_tui_shm *a, *b, *got;
	int ida, idb;

	reset_hooks();
	mitee_tui_shm_init(&pool);
	assert(!pool.closed);

	assert(IS_ERR(mitee_tui_shm_alloc(&pool, 0)));
	assert(PTR_ERR(mitee_tui_shm_alloc(&pool, 0)) == -EINVAL);
	vmalloc_fail = 1;
	assert(IS_ERR(mitee_tui_shm_alloc(&pool, 4096)));
	assert(PTR_ERR(mitee_tui_shm_alloc(&pool, 4096)) == -ENOMEM);
	vmalloc_fail = 0;

	a = mitee_tui_shm_alloc(&pool, 1);
	assert(!IS_ERR(a));
	assert(vmalloc_last_size == 4096);
	assert(a->size == 4096);
	assert(a->id == 1);
	assert(a->refs.refs == 2);
	assert(a->buffer != NULL);
	ida = a->id;

	b = mitee_tui_shm_alloc(&pool, 5000);
	assert(!IS_ERR(b));
	assert(b->size == 8192);
	assert(b->id == 2);
	assert(b->refs.refs == 2);
	idb = b->id;

	assert(mitee_tui_shm_range(a, 0, 1));
	assert(!mitee_tui_shm_range(a, 0, 0));
	assert(!mitee_tui_shm_range(a, 1, 1));
	assert(mitee_tui_shm_range(b, 0, 2));
	assert(mitee_tui_shm_range(b, 1, 1));
	assert(!mitee_tui_shm_range(b, 1, 2));
	assert(!mitee_tui_shm_range(b, 0, 3));

	got = mitee_tui_shm_get(&pool, ida);
	assert(got == a && a->refs.refs == 3);
	assert(mitee_tui_shm_get(&pool, 0) == NULL);
	assert(mitee_tui_shm_get(&pool, -1) == NULL);
	assert(mitee_tui_shm_get(&pool, 999) == NULL);
	mitee_tui_shm_put(got);
	assert(a->refs.refs == 2);

	mitee_tui_shm_retire(&pool, a);
	assert(a->refs.refs == 1);
	assert(mitee_tui_shm_get(&pool, ida) == NULL);
	mitee_tui_shm_retire(&pool, a);
	assert(a->refs.refs == 1);
	mitee_tui_shm_put(a);

	assert(mitee_tui_shm_remove(&pool, 0) == -EINVAL);
	assert(mitee_tui_shm_remove(&pool, 999) == -EINVAL);
	assert(mitee_tui_shm_remove(&pool, idb) == 0);
	assert(b->refs.refs == 1);
	mitee_tui_shm_put(b);

	a = mitee_tui_shm_alloc(&pool, 4096);
	assert(!IS_ERR(a));
	b = mitee_tui_shm_alloc(&pool, 8192);
	assert(!IS_ERR(b));
	assert(a->refs.refs == 2 && b->refs.refs == 2);
	mitee_tui_shm_close(&pool);
	assert(pool.closed);
	assert(a->refs.refs == 1 && b->refs.refs == 1);
	mitee_tui_shm_put(a);
	mitee_tui_shm_put(b);
	assert(mitee_tui_shm_get(&pool, 1) == NULL);
	assert(mitee_tui_shm_remove(&pool, 1) == -ESHUTDOWN);
	assert(IS_ERR(mitee_tui_shm_alloc(&pool, 4096)));
	assert(PTR_ERR(mitee_tui_shm_alloc(&pool, 4096)) == -ESHUTDOWN);
	mitee_tui_shm_close(&pool);
}

static void test_tui_core(void)
{
	struct mitee_tui_shm_pool pool;
	struct mitee_tui tui;
	struct mitee_tui_command cmd;
	struct mitee_tui_response resp, out;

	reset_hooks();
	mitee_tui_shm_init(&pool);
	mitee_tui_init(&tui, &pool);
	assert(tui.shm_pool == &pool);
	assert(tui.clients == 0);
	assert(!tui.closed && !tui.pending && !tui.et && !tui.event_active);

	tui.clients = (u32)-1;
	assert(mitee_tui_client_open(&tui) == -EOVERFLOW);
	tui.clients = 0;
	assert(mitee_tui_client_open(&tui) == 0);
	assert(tui.clients == 1);
	assert(mitee_tui_client_open(&tui) == 0);
	assert(tui.clients == 2);
	mitee_tui_client_release(&tui);
	assert(tui.clients == 1);
	mitee_tui_client_release(&tui);
	assert(tui.clients == 0);
	mitee_tui_client_release(&tui);
	assert(tui.clients == 0);

	assert(mitee_tui_client_open(&tui) == 0);
	tui.pending = true;
	mitee_tui_client_release(&tui);
	assert(tui.closed == true);
	tui.closed = false;
	tui.pending = false;
	tui.clients = 1;

	tui.id = 0x1234;
	memset(&cmd, 0, sizeof(cmd));
	assert(mitee_tui_receive(&tui, &cmd) == 0);
	assert(cmd.id == 0x1234);
	tui.event_active = true;
	assert(mitee_tui_poll_event(&tui) == 1);
	assert(tui.event_active == false);
	assert(mitee_tui_poll_event(&tui) == 0);
	tui.closed = true;
	assert(mitee_tui_receive(&tui, &cmd) == -ESHUTDOWN);
	assert(mitee_tui_poll_event(&tui) == -ESHUTDOWN);
	assert(mitee_tui_client_open(&tui) == -ESHUTDOWN);
	tui.closed = false;

	memset(&resp, 0, sizeof(resp));
	tui.id = 7;
	tui.pending = true;
	tui.et = false;
	resp.id = 7;
	resp.ve = 0;
	resp.data.maximum.width = 100;
	assert(mitee_tui_ack(&tui, &resp) == 0);
	assert(tui.et == true);
	assert(tui.response.id == 7 && tui.response.ve == 0);
	assert(tui.response.data.maximum.width == 100);
	assert(tui.response_ready.done == 1);
	assert(mitee_tui_ack(&tui, &resp) == -EINVAL);
	tui.et = false;
	resp.id = 8;
	assert(mitee_tui_ack(&tui, &resp) == -EINVAL);
	resp.id = 7;
	resp.ve = 3;
	assert(mitee_tui_ack(&tui, &resp) == -EINVAL);
	resp.ve = 2;
	assert(mitee_tui_ack(&tui, &resp) == 0);

	tui.pending = false;
	tui.et = false;
	tui.clients = 1;
	wait_mode = WAIT_ACK;
	wait_max_width = 1920;
	wait_max_cycles = 1080;
	memset(&out, 0, sizeof(out));
	assert(mitee_tui_request(&tui, 1, &out) == 0);
	assert(wait_last_timeout == 1250);
	assert(out.id == 1 && out.ve == 0);
	assert(out.data.maximum.width == 1920);
	assert(out.data.maximum.N1_CONS == 1080);
	assert(tui.id == 0 && !tui.pending && !tui.event_active);

	wait_mode = WAIT_ACK_VE1;
	assert(mitee_tui_request(&tui, 2, &out) == 3);
	wait_mode = WAIT_ACK_VE2;
	assert(mitee_tui_request(&tui, 2, &out) == 1);

	tui.pending = false;
	tui.et = false;
	tui.clients = 0;
	wait_mode = WAIT_ACK;
	assert(mitee_tui_request(&tui, 1, &out) == 3);
	tui.clients = 1;

	wait_mode = WAIT_TIMEOUT;
	assert(mitee_tui_request(&tui, 1, &out) == 8);
	assert(tui.closed == true);
	assert(tui.id == 0 && !tui.pending && !tui.event_active);

	tui.closed = false;
	mitee_tui_cancel(&tui);
	assert(tui.closed == true);
	assert(tui.response_ready.done == 1);
	mitee_tui_close(&tui);
	assert(tui.closed == true);

	mitee_tui_init(&tui, &pool);
	assert(!tui.closed && tui.clients == 0);
}

static void test_rpc(void)
{
	struct mitee_tui_shm_pool pool;
	struct mitee_tui tui;
	struct optee_msg_param_value val;
	struct mitee_tui_shm *shm;
	u64 outb[4];
	u32 outsz, fbuf[1024];
	u32 fontid;
	int i;

	reset_hooks();
	mitee_tui_shm_init(&pool);
	mitee_tui_init(&tui, &pool);
	assert(mitee_tui_client_open(&tui) == 0);
	assert(mitee_tui_rpc(NULL, &val, outb, 32, &outsz) == 5);
	assert(mitee_tui_rpc(&tui, NULL, outb, 32, &outsz) == 5);
	assert(mitee_tui_rpc(&tui, &val, outb, 32, NULL) == 5);

	tui.closed = true;
	memset(&val, 0, sizeof(val));
	val.a = 1;
	assert(mitee_tui_rpc(&tui, &val, outb, 32, &outsz) == 3);
	assert(outsz == 0);
	tui.closed = false;

	memset(&val, 0, sizeof(val));
	val.a = 0;
	assert(mitee_tui_rpc(&tui, &val, outb, 32, &outsz) == (u32)-1);
	assert(outsz == 0);

	memset(&val, 0, sizeof(val));
	memset(outb, 0xaa, sizeof(outb));
	val.a = 1;
	wait_mode = WAIT_ACK;
	wait_max_width = 1920;
	wait_max_cycles = 1080;
	assert(mitee_tui_rpc(&tui, &val, outb, 32, &outsz) == 0);
	assert(outsz == 32);
	assert(outb[0] == 1920 && outb[1] == 1080);
	assert(outb[2] == 0 && outb[3] == 0);
	val.a = 1;
	outsz = 7;
	assert(mitee_tui_rpc(&tui, &val, outb, 31, &outsz) == 5);
	assert(outsz == 0);
	outsz = 7;
	assert(mitee_tui_rpc(&tui, &val, NULL, 32, &outsz) == 5);
	assert(outsz == 0);

	memset(&val, 0, sizeof(val));
	val.a = 2;
	wait_mode = WAIT_ACK;
	assert(mitee_tui_rpc(&tui, &val, outb, 32, &outsz) == 0);
	val.a = 3;
	wait_mode = WAIT_ACK;
	assert(mitee_tui_rpc(&tui, &val, outb, 32, &outsz) == 0);
	assert(val.a == 0);
	val.a = 9;
	assert(mitee_tui_rpc(&tui, &val, outb, 32, &outsz) == 1);

	memset(&val, 0, sizeof(val));
	shm = mitee_tui_shm_alloc(&pool, 4096);
	assert(!IS_ERR(shm));
	fontid = shm->id;
	assert(mitee_tui_shm_range(shm, 0, 1));
	for (i = 0; i < 1024; i++)
		((u32 *)shm->buffer)[i] = 0x5a000000U + (u32)i;
	mitee_tui_shm_put(shm);

	val.a = 4;
	val.b = 0;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 5);
	val.b = sizeof(fbuf) + 1;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 5);
	val.b = 1024;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, NULL, sizeof(fbuf), &outsz) == 5);

	wait_mode = WAIT_ACK;
	wait_font_id = 1234;
	wait_font_size = 4096;
	val.a = 4;
	val.b = 1024;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 5);
	assert(tui.font == NULL);

	wait_font_id = fontid;
	wait_font_size = 8192;
	val.a = 4;
	val.b = 1024;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 5);
	assert(tui.font == NULL);
	assert(mitee_tui_shm_get(&pool, fontid) == NULL);

	shm = mitee_tui_shm_alloc(&pool, 4096);
	assert(!IS_ERR(shm));
	fontid = shm->id;
	for (i = 0; i < 1024; i++)
		((u32 *)shm->buffer)[i] = 0x5a000000U + (u32)i;
	mitee_tui_shm_put(shm);

	wait_mode = WAIT_ACK;
	wait_font_id = fontid;
	wait_font_size = 4096;
	val.a = 4;
	val.b = 1024;
	val.c = 0;
	memset(fbuf, 0, sizeof(fbuf));
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(outsz == 1024);
	assert(val.b == 4096);
	assert(fbuf[0] == 0x5a000000U && fbuf[255] == 0x5a0000ffU);
	assert(tui.font != NULL && tui.font_size == 4096);
	shm = mitee_tui_shm_get(&pool, fontid);
	assert(shm && shm->refs.refs == 3);
	mitee_tui_shm_put(shm);
	val.c = 1024;
	val.b = 1024;
	memset(fbuf, 0, sizeof(fbuf));
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(outsz == 1024);
	assert(val.b == 1024);
	assert(fbuf[0] == 0x5a000100U && fbuf[255] == 0x5a0001ffU);
	assert(tui.font != NULL);
	val.c = 4096;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 5);
	val.c = 3072;
	val.b = 1024;
	memset(fbuf, 0, sizeof(fbuf));
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(outsz == 1024);
	assert(fbuf[0] == 0x5a000300U && fbuf[255] == 0x5a0003ffU);
	assert(tui.font == NULL && tui.font_size == 0);
	assert(mitee_tui_shm_get(&pool, fontid) == NULL);

	shm = mitee_tui_shm_alloc(&pool, 4096);
	assert(!IS_ERR(shm));
	fontid = shm->id;
	mitee_tui_shm_put(shm);
	wait_mode = WAIT_ACK;
	wait_font_id = fontid;
	wait_font_size = 4096;
	val.a = 4;
	val.b = 1024;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(tui.font != NULL);
	val.a = 3;
	wait_mode = WAIT_ACK;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(val.a == 0);
	assert(tui.font == NULL && tui.font_size == 0);
	assert(mitee_tui_shm_get(&pool, fontid) == NULL);

	shm = mitee_tui_shm_alloc(&pool, 4096);
	assert(!IS_ERR(shm));
	fontid = shm->id;
	mitee_tui_shm_put(shm);
	wait_mode = WAIT_ACK;
	wait_font_id = fontid;
	wait_font_size = 4096;
	val.a = 4;
	val.b = 1024;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(tui.font != NULL);
	shm = mitee_tui_shm_alloc(&pool, 4096);
	assert(!IS_ERR(shm));
	fontid = shm->id;
	mitee_tui_shm_put(shm);
	wait_font_id = fontid;
	wait_font_size = 4096;
	val.b = 1024;
	val.c = 0;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 0);
	assert(tui.font != NULL);
	wait_mode = WAIT_TIMEOUT;
	tui.closed = false;
	tui.clients = 1;
	assert(mitee_tui_rpc(&tui, &val, fbuf, sizeof(fbuf), &outsz) == 8);
	assert(tui.closed == true);
	assert(tui.font == NULL);
}

static void setup_device(struct mitee_tui_device **out,
			 struct mitee_msgq_owner *owner,
			 struct mitee_rpc_dispatch *rpc)
{
	reset_hooks();
	*out = mitee_tui_device_create(NULL, owner, rpc);
	assert(!IS_ERR(*out));
}

static void test_device_lifecycle(void)
{
	struct mitee_msgq_owner owner;
	struct mitee_rpc_dispatch rpc;
	struct mitee_tui_device *dev;
	struct mitee_tui_endpoint *ep0, *ep1;
	struct inode inode;
	struct file file;
	u32 cmdbuf;

	memset(&owner, 0, sizeof(owner));
	memset(&rpc, 0, sizeof(rpc));

	reset_hooks();
	assert(IS_ERR(mitee_tui_device_create(NULL, NULL, &rpc)));
	assert(PTR_ERR(mitee_tui_device_create(NULL, NULL, &rpc)) == -EINVAL);
	assert(IS_ERR(mitee_tui_device_create(NULL, &owner, NULL)));
	assert(PTR_ERR(mitee_tui_device_create(NULL, &owner, NULL)) == -EINVAL);

	reset_hooks();
	class_fail = 1;
	dev = mitee_tui_device_create(NULL, &owner, &rpc);
	assert(IS_ERR(dev));
	assert(PTR_ERR(dev) == -ENOMEM);
	assert(class_create_calls == 1);
	assert(chrdev_alloc_calls == 0);

	reset_hooks();
	chrdev_fail = 1;
	dev = mitee_tui_device_create(NULL, &owner, &rpc);
	assert(IS_ERR(dev));
	assert(PTR_ERR(dev) == -EIO);
	assert(class_create_calls == 1 && class_destroy_calls == 1);

	reset_hooks();
	cdev_add_fail_at = 2;
	dev = mitee_tui_device_create(NULL, &owner, &rpc);
	assert(IS_ERR(dev));
	assert(PTR_ERR(dev) == -EIO);
	assert(cdev_add_calls == 2 && cdev_del_calls == 1);
	assert(class_create_calls == 2 && class_destroy_calls == 2);
	assert(chrdev_alloc_calls == 2 && chrdev_unreg_calls == 2);

	setup_device(&dev, &owner, &rpc);
	assert(cdev_add_calls == 2 && class_create_calls == 2);
	assert(chrdev_alloc_calls == 2);
	assert(dev->published == true);
	assert(dev->detached == false);
	assert(dev->owner == &owner && dev->rpc == &rpc);
	assert(dev->refs.refs == 3);
	ep0 = dev->endpoints[0];
	ep1 = dev->endpoints[1];
	assert(ep0 && ep1 && ep0 != ep1);
	assert(ep0->context == dev && ep1->context == dev);
	assert(strcmp(ep0->dev.name, "mitee-tui") == 0);
	assert(strcmp(ep1->dev.name, "mitee-tui-supp") == 0);
	assert(ep0->cdev.owner == THIS_MODULE);
	assert(ep0->cdev.ops && ep0->cdev.ops->open == mitee_tui_open);
	assert(ep0->cdev.ops->release == mitee_tui_release);
	assert(ep0->cdev.ops->poll == mitee_tui_poll);
	assert(ep0->cdev.ops->unlocked_ioctl == mitee_tui_ioctl);
	assert(ep0->dev.release == mitee_tui_endpoint_release);
	assert(ep0->class == ep0->dev.class);
	assert(ep0->dev.parent == NULL);

	memset(&inode, 0, sizeof(inode));
	memset(&file, 0, sizeof(file));
	inode.i_cdev = &ep0->cdev;
	dev->published = false;
	assert(mitee_tui_open(&inode, &file) == -EAGAIN);
	assert(dev->tui.clients == 0);
	assert(ep0->dev.refcount == 1);
	dev->published = true;
	assert(mitee_tui_open(&inode, &file) == 0);
	assert(dev->tui.clients == 1);
	assert(file.private_data == ep0);
	assert(ep0->dev.refcount == 2);

	dev->tui.id = 0x55;
	assert(mitee_tui_ioctl(&file, 0x7501, 0) == -EINVAL);
	assert(mitee_tui_ioctl(&file, 0x74ff, 0) == -ENOTTY);
	assert(mitee_tui_ioctl(&file, 0x7401, 0) == 0);
	assert(mitee_tui_ioctl(&file, 0x7404, 0) == 0);
	memset(&cmdbuf, 0, sizeof(cmdbuf));
	assert(mitee_tui_ioctl(&file, 0x7402, (unsigned long)&cmdbuf) == 0);
	assert(cmdbuf == 0x55);
	copy_fail_to = 1;
	assert(mitee_tui_ioctl(&file, 0x7402, (unsigned long)&cmdbuf) == -EFAULT);
	copy_fail_to = 0;

	rpc_reg_ret = 0;
	assert(mitee_tui_ioctl(&file, 0x7406, 0) == 0);
	assert(rpc_reg_calls == 1);
	assert(rpc_reg_rpc == &rpc);
	assert(rpc_reg_module == 1 && rpc_reg_op == 3);
	assert(rpc_reg_cb == mitee_tui_rpc);
	assert(rpc_reg_data == &dev->tui);
	assert(dev->ie_t == true);
	rpc_reg_ret = -EIO;
	assert(mitee_tui_ioctl(&file, 0x7406, 0) == -EIO);
	assert(rpc_reg_calls == 2);
	rpc_reg_ret = 0;
	dev->tui.closed = true;
	assert(mitee_tui_ioctl(&file, 0x7406, 0) == -ESHUTDOWN);
	dev->tui.closed = false;
	dev->detached = true;
	assert(mitee_tui_ioctl(&file, 0x7406, 0) == -ESHUTDOWN);
	assert(mitee_tui_ioctl(&file, 0x7401, 0) == -ESHUTDOWN);
	dev->detached = false;

	reset_hooks();
	dev->nlock = false;
	dev->token = 0;
	owner_call_reply0 = 7;
	assert(mitee_tui_ioctl(&file, 0x7405, 0) == 0);
	assert(owner_call_calls == 2);
	assert(owner_call_owner == &owner);
	assert(dev->token == 7 && dev->nlock == true);
	assert(owner_call_keys[0] == 13);
	assert(owner_call_keys[1] ==
	       (7ULL | 0x1020000000000ULL));
	assert(owner_call_keys[2] == 12);
	mitee_tui_ioctl(&file, 0x7405, 0);
	assert(owner_call_calls == 3);
	dev->nlock = false;
	owner_call_ret = -EIO;
	assert(mitee_tui_ioctl(&file, 0x7405, 0) == -EIO);
	owner_call_ret = 0;
	owner_call_reply0 = 0;
	assert(mitee_tui_ioctl(&file, 0x7405, 0) == -EPROTO);
	owner_call_reply0 = 12;
	dev->nlock = false;
	mitee_tui_ioctl(&file, 0x7405, 0);
	assert(dev->token == 12 && dev->nlock == true);

	{
		struct mitee_tui_ack_buffer ab;
		struct mitee_tui_response aresp;

		memset(&aresp, 0, sizeof(aresp));
		dev->tui.id = 9;
		dev->tui.pending = true;
		dev->tui.et = false;
		dev->tui.closed = false;
		aresp.id = 9;
		aresp.ve = 0;
		aresp.data.maximum.width = 77;
		ab.u32_data = (u64)(uintptr_t)&aresp;
		ab.size = 7;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == -EINVAL);
		ab.size = 41;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == -EINVAL);
		ab.size = 8;
		aresp.id = 1;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == -EINVAL);
		aresp.id = 4;
		ab.size = 32;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == -EINVAL);
		aresp.id = 9;
		aresp.ve = 1;
		ab.size = 8;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == 0);
		assert(dev->tui.et == true);
		dev->tui.et = false;
		dev->tui.pending = true;
		aresp.ve = 0;
		ab.size = 16;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == 0);
		copy_fail_from = 1;
		assert(mitee_tui_ack_ioctl(dev, (void __user *)&ab) == -EFAULT);
		copy_fail_from = 0;
		dev->tui.pending = false;
	}

	{
		struct mitee_tui_alloc al;
		struct mitee_tui_shm *shm;
		struct vm_area_struct vma;
		int id, fd;

		reset_hooks();
		memset(&al, 0, sizeof(al));
		strcpy(al.name, "tui-font");
		al.size = 4096;
		assert(mitee_tui_ioctl(&file, 0x7407, (unsigned long)&al) == 0);
		assert(anon_calls == 1);
		assert(strcmp(anon_name, "tui-font") == 0);
		assert(anon_fops && anon_fops->mmap == mitee_tui_fd_mmap);
		assert(anon_fops->release == mitee_tui_fd_release);
		assert(anon_flags == O_RDWR);
		assert(last_get_fd_flags == O_CLOEXEC);
		assert(al.flags == 1 && al.id == 1 && al.fd == 41 &&
		       al.reserved == 0);
		assert(install_calls == 1 && last_install_fd == 41);
		id = al.id;
		fd = al.fd;
		assert(installed_file && installed_file->private_data == anon_priv);
		shm = anon_priv;
		assert(shm && shm->id == id && shm->size == 4096);
		assert(shm->refs.refs == 2);
		{
			struct mitee_tui_alloc bad = al;

			bad.flags = 1;
			assert(mitee_tui_alloc_ioctl(dev,
						     (void __user *)&bad) ==
			       -EINVAL);
			bad = al;
			bad.name[0] = 0;
			assert(mitee_tui_alloc_ioctl(dev,
						     (void __user *)&bad) ==
			       -EINVAL);
			bad = al;
			memset(bad.name, 'A', sizeof(bad.name));
			assert(mitee_tui_alloc_ioctl(dev,
						     (void __user *)&bad) ==
			       -EINVAL);
			copy_fail_from = 1;
			assert(mitee_tui_alloc_ioctl(dev,
						     (void __user *)&bad) ==
			       -EFAULT);
			copy_fail_from = 0;
		}
		memset(&vma, 0, sizeof(vma));
		vma.vm_start = 0;
		vma.vm_end = 4096;
		vma.vm_pgoff = 0;
		remap_ret = 0;
		assert(mitee_tui_fd_mmap(installed_file, &vma) == 0);
		assert(vma.vm_flags == (VM_DONTEXPAND | VM_DONTDUMP));
		assert(remap_calls == 1 && remap_addr == shm->buffer &&
		       remap_pgoff == 0);
		memset(&vma, 0, sizeof(vma));
		vma.vm_start = 0;
		vma.vm_end = 8192;
		vma.vm_pgoff = 0;
		assert(mitee_tui_fd_mmap(installed_file, &vma) == -EINVAL);
		vma.vm_end = 4096;
		vma.vm_pgoff = 1;
		assert(mitee_tui_fd_mmap(installed_file, &vma) == -EINVAL);
		{
			struct mitee_tui_alloc fr;

			memset(&fr, 0, sizeof(fr));
			fr.id = id;
			fr.flags = 0;
			assert(mitee_tui_free_ioctl(dev, (void __user *)&fr) ==
			       0);
			assert(shm->refs.refs == 1);
			fr.flags = 1;
			assert(mitee_tui_free_ioctl(dev, (void __user *)&fr) ==
			       -EINVAL);
			copy_fail_from = 1;
			fr.flags = 0;
			assert(mitee_tui_free_ioctl(dev, (void __user *)&fr) ==
			       -EFAULT);
			copy_fail_from = 0;
		}
		assert(mitee_tui_fd_release(NULL, installed_file) == 0);
		installed_file->private_data = NULL;
		free(installed_file);
		installed_file = NULL;
		assert(fd == 41);
		reset_hooks();
		memset(&al, 0, sizeof(al));
		strcpy(al.name, "tui-font");
		al.size = 4096;
		unused_fd_fail = 1;
		assert(mitee_tui_alloc_ioctl(dev, (void __user *)&al) == -ENOMEM);
		assert(mitee_tui_shm_get(&dev->shm_pool, 1) == NULL);
		reset_hooks();
		anon_fail = 1;
		memset(&al, 0, sizeof(al));
		strcpy(al.name, "tui-font");
		al.size = 4096;
		assert(mitee_tui_alloc_ioctl(dev, (void __user *)&al) == -ENOMEM);
		assert(put_fd_calls == 1 && last_put_fd == 41);
		assert(mitee_tui_shm_get(&dev->shm_pool, 1) == NULL);
		reset_hooks();
		memset(&al, 0, sizeof(al));
		strcpy(al.name, "tui-font");
		al.size = 4096;
		copy_fail_to = 1;
		assert(mitee_tui_alloc_ioctl(dev, (void __user *)&al) == -EFAULT);
		assert(put_fd_calls == 1);
		assert(mitee_tui_shm_get(&dev->shm_pool, 1) == NULL);
		copy_fail_to = 0;
	}

	{
		struct poll_table_struct pt;
		__poll_t ev;

		memset(&pt, 0, sizeof(pt));
		pt._qproc = poll_qproc;
		dev->tui.event_active = false;
		dev->tui.closed = false;
		ev = mitee_tui_poll(&file, &pt);
		assert(ev == 0);
		assert(seen_wq == &dev->tui.event);
		dev->tui.event_active = true;
		ev = mitee_tui_poll(&file, NULL);
		assert(ev == (EPOLLIN | EPOLLRDNORM));
		dev->tui.closed = true;
		ev = mitee_tui_poll(&file, NULL);
		assert(ev == (EPOLLERR | EPOLLHUP));
		dev->tui.closed = false;
	}

	assert(mitee_tui_release(&inode, &file) == 0);
	assert(dev->tui.clients == 0);
	assert(ep0->dev.refcount == 1);

	reset_hooks();
	dev->ie_t = true;
	mitee_tui_device_unregister(dev);
	assert(cdev_del_calls == 2);
	assert(chrdev_unreg_calls == 2);
	assert(class_destroy_calls == 2);
	assert(rpc_unreg_calls == 1);
	assert(rpc_unreg_module == 1 && rpc_unreg_op == 3);

	setup_device(&dev, &owner, &rpc);
	dev->tui.closed = false;
	mitee_tui_device_cancel(dev);
	assert(dev->tui.closed == true);
	reset_hooks();
	mitee_tui_device_unregister(dev);
	assert(cdev_del_calls == 2);
}

int main(void)
{
	struct mitee_tee compat;

	memset(&compat, 0, sizeof(compat));
	compat.tui = NULL;
	assert(compat.tui == NULL);

	test_shm();
	test_tui_core();
	test_rpc();
	test_device_lifecycle();
	printf("host tui tests: ALL PASS\n");
	return 0;
}
