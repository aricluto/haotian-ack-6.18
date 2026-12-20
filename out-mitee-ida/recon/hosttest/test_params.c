#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/i2c.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/vmalloc.h>
#include "mitee_params.h"
#include "mitee_memory.h"
#include "mitee_shm.h"
#include "mitee_tee.h"

/* Minimal registry lookup used by from_params; mirrors mitee_memory_get. */
struct tee_shm *mitee_memory_get(struct mitee_shm_registry *reg, u64 id,
				 bool by_handle)
{
	struct mitee_memory *mem;

	if (id == (by_handle ? ~0ULL : 0ULL))
		return NULL;
	mutex_lock(&reg->lock);
	if (reg->closed) {
		mutex_unlock(&reg->lock);
		return ERR_PTR(-EINVAL);
	}
	list_for_each_entry(mem, &reg->entries, link) {
		if (mem->retired || !!(mem->registered) != by_handle)
			continue;
		if (by_handle) {
			if (id != mem->handle)
				continue;
		} else if (id != (u64)(unsigned long)mem->shm) {
			continue;
		}
		if (refcount_inc_not_zero(&mem->shm->refcount)) {
			mutex_unlock(&reg->lock);
			return mem->shm;
		}
		break;
	}
	mutex_unlock(&reg->lock);
	return ERR_PTR(-EINVAL);
}

static int put_calls;
static struct tee_shm *put_last;

void hosttest_tee_shm_put(struct tee_shm *shm)
{
	put_calls++;
	put_last = shm;
	if (shm && shm->refcount.refs > 0)
		shm->refcount.refs--;
}

/* Fake vmap/vunmap. */
static u8 fake_vmap_buf[0x1000];
static int vmap_calls;
static int vunmap_calls;
static int fake_vmap_fail;
static struct page **seen_vmap_pages;
static unsigned int seen_vmap_count;
static unsigned long seen_vmap_flags;
static pgprot_t seen_vmap_prot;

void *vmap(struct page **pages, unsigned int count, unsigned long flags,
	   pgprot_t prot)
{
	vmap_calls++;
	seen_vmap_pages = pages;
	seen_vmap_count = count;
	seen_vmap_flags = flags;
	seen_vmap_prot = prot;
	if (fake_vmap_fail)
		return NULL;
	return fake_vmap_buf;
}

void vunmap(const void *addr)
{
	vunmap_calls++;
	assert(addr == fake_vmap_buf);
}

/* Fake i2c core. */
static struct i2c_adapter fake_adap;
static struct i2c_algorithm fake_algo;
static int adapter_nr_ok;
static int adapter_gets;
static int adapter_puts;
static int get_nr;
static u32 fake_functionality;
static int xfer_ret;
static int xfer_calls;
static struct i2c_msg last_msg;
static struct i2c_adapter *last_adap;

static u32 fake_functionality_fn(struct i2c_adapter *adap)
{
	(void)adap;
	return fake_functionality;
}

struct i2c_adapter *i2c_get_adapter(int nr)
{
	adapter_gets++;
	get_nr = nr;
	if (nr != adapter_nr_ok)
		return NULL;
	return &fake_adap;
}

void i2c_put_adapter(struct i2c_adapter *adap)
{
	adapter_puts++;
	assert(adap == &fake_adap);
}

int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
	xfer_calls++;
	last_adap = adap;
	if (num == 1)
		last_msg = msgs[0];
	return xfer_ret;
}

static void reset_counts(void)
{
	put_calls = 0;
	put_last = NULL;
	vmap_calls = 0;
	vunmap_calls = 0;
	fake_vmap_fail = 0;
	seen_vmap_pages = NULL;
	seen_vmap_count = 0;
	seen_vmap_flags = 0;
	seen_vmap_prot = 0;
	adapter_nr_ok = 5;
	adapter_gets = 0;
	adapter_puts = 0;
	get_nr = -1;
	fake_functionality = I2C_FUNC_I2C | I2C_FUNC_10BIT_ADDR;
	xfer_ret = 1;
	xfer_calls = 0;
	last_adap = NULL;
	memset(&last_msg, 0, sizeof(last_msg));
}

/* Registry helpers. */
static void reg_init(struct mitee_tee *tee)
{
	memset(tee, 0, sizeof(*tee));
	mutex_init(&tee->memory.lock);
	INIT_LIST_HEAD(&tee->memory.entries);
	INIT_LIST_HEAD(&tee->memory.pending_vm);
	tee->memory.tee = tee;
}

static struct mitee_memory *reg_add(struct mitee_tee *tee, struct tee_shm *shm,
				    bool registered, u64 handle)
{
	struct mitee_memory *mem;

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	assert(mem != NULL);
	mem->shm = shm;
	mem->registered = registered ? 1 : 0;
	mem->handle = handle;
	list_add_tail(&mem->link, &tee->memory.entries);
	return mem;
}

static void reg_clear(struct mitee_tee *tee)
{
	struct mitee_memory *mem, *tmp;

	list_for_each_entry_safe(mem, tmp, &tee->memory.entries, link) {
		list_del(&mem->link);
		kfree(mem);
	}
}

static void shm_init(struct tee_shm *shm, size_t size, phys_addr_t paddr,
		     void *kaddr, unsigned int offset, u32 flags)
{
	memset(shm, 0, sizeof(*shm));
	shm->size = size;
	shm->paddr = paddr;
	shm->kaddr = kaddr;
	shm->offset = offset;
	shm->flags = flags;
	refcount_set(&shm->refcount, 1);
}

struct test_arg {
	struct optee_msg_arg hdr;
	struct optee_msg_param params[4];
};

static void i2c_env(struct mitee_tee *tee, struct tee_shm *shm, u64 handle,
		    unsigned int shm_offset, u32 shm_flags, void *kaddr,
		    size_t shm_size)
{
	reg_init(tee);
	shm_init(shm, shm_size, 0x120000, kaddr, shm_offset, shm_flags);
	reg_add(tee, shm, true, handle);
}

static void i2c_arg_setup(struct test_arg *a, struct tee_shm *shm, u64 handle,
			  u64 off, u64 len, u64 addr, u64 nr, u64 a0, u64 a1)
{
	memset(a, 0, sizeof(*a));
	a->hdr.num_params = 4;
	a->params[0].attr = 1;
	a->params[0].u.value.a = a0;
	a->params[0].u.value.b = nr;
	a->params[0].u.value.c = addr;
	a->params[1].attr = 1;
	a->params[1].u.value.a = a1;
	a->params[2].attr = 7;
	a->params[2].u.fmem.offs_low = (u32)off;
	a->params[2].u.fmem.offs_high = (u16)(off >> 32);
	a->params[2].u.fmem.internal_offs = (u16)shm->offset;
	a->params[2].u.fmem.size = len;
	a->params[2].u.fmem.global_id = handle;
	a->params[3].attr = 2;
}

static void test_from_params_values(void)
{
	struct mitee_tee tee;
	struct optee_msg_param src[3];
	struct tee_param out[3];
	u8 bad_types[] = { 4, 8, 12, 13 };

	reg_init(&tee);
	memset(src, 0, sizeof(src));
	memset(out, 0x5a, sizeof(out));

	assert(mitee_from_params(&tee, out, 0, src, true) == 0);

	memset(src, 0, sizeof(src));
	memset(out, 0, sizeof(out));
	src[0].attr = 1;
	src[0].u.value.a = 0x1111111122222222ULL;
	src[0].u.value.b = 0x3333333344444444ULL;
	src[0].u.value.c = 0x5555555566666666ULL;
	src[1].attr = 0;
	src[1].u.value.a = 0xdead;
	src[1].u.value.b = 0xbeef;
	src[1].u.value.c = 0xcafe;
	src[2].attr = 3;
	src[2].u.value.a = 7;
	src[2].u.value.b = 8;
	src[2].u.value.c = 9;
	out[0].attr = 0xdeadbeef;
	out[1].attr = 0xdeadbeef;
	assert(mitee_from_params(&tee, out, 3, src, true) == 0);
	assert(out[0].attr == 1);
	assert(out[0].u.value.a == src[0].u.value.a);
	assert(out[0].u.value.b == src[0].u.value.b);
	assert(out[0].u.value.c == src[0].u.value.c);
	assert(out[1].attr == 0);
	assert(out[1].u.value.a == 0 && out[1].u.value.b == 0 &&
	       out[1].u.value.c == 0);
	assert(out[2].attr == 3);
	assert(out[2].u.value.a == 7 && out[2].u.value.b == 8 &&
	       out[2].u.value.c == 9);

	/* attr > 0xff rejected */
	src[0].attr = 0x100;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);

	/* invalid memref/meta types */
	for (size_t i = 0; i < sizeof(bad_types); i++) {
		memset(src, 0, sizeof(src));
		src[0].attr = bad_types[i];
		assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	}
	reg_clear(&tee);
}

static void test_from_params_handle(void)
{
	struct mitee_tee tee;
	struct tee_shm shm;
	struct optee_msg_param src[1];
	struct tee_param out[1];

	reset_counts();
	reg_init(&tee);
	shm_init(&shm, 0x1000, 0, NULL, 0x50, 0);
	reg_add(&tee, &shm, true, 0x77);
	memset(src, 0, sizeof(src));
	memset(out, 0, sizeof(out));

	src[0].attr = 7;
	src[0].u.fmem.offs_low = 0x40;
	src[0].u.fmem.offs_high = 0;
	src[0].u.fmem.internal_offs = 0x50;
	src[0].u.fmem.size = 0x100;
	src[0].u.fmem.global_id = 0x77;
	assert(mitee_from_params(&tee, out, 1, src, true) == 0);
	assert(out[0].attr == 7);
	assert(out[0].u.memref.shm_offs == 0x40);
	assert(out[0].u.memref.size == 0x100);
	assert(out[0].u.memref.shm == &shm);
	assert(shm.refcount.refs == 2);
	mitee_params_put(out, 1);
	assert(put_calls == 1);
	assert(put_last == &shm);
	assert(shm.refcount.refs == 1);

	/* unknown handle */
	put_calls = 0;
	src[0].u.fmem.global_id = 0x78;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	assert(put_calls == 0);
	assert(shm.refcount.refs == 1);

	/* internal offset mismatch puts current shm */
	put_calls = 0;
	src[0].u.fmem.global_id = 0x77;
	src[0].u.fmem.internal_offs = 0x51;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	assert(put_calls == 1);
	assert(put_last == &shm);
	assert(shm.refcount.refs == 1);

	/* offset past shm end */
	put_calls = 0;
	src[0].u.fmem.internal_offs = 0x50;
	src[0].u.fmem.offs_low = 0x1001;
	src[0].u.fmem.size = 0x10;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	assert(put_calls == 1);
	assert(shm.refcount.refs == 1);

	/* size overflows remaining shm */
	put_calls = 0;
	src[0].u.fmem.offs_low = 0x800;
	src[0].u.fmem.size = 0x801;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	assert(put_calls == 1);
	assert(shm.refcount.refs == 1);

	/* offs_high is combined into bit 32..47 */
	put_calls = 0;
	shm.size = 0x30000000000ULL;
	src[0].u.fmem.offs_low = 0x10;
	src[0].u.fmem.offs_high = 0x12;
	src[0].u.fmem.size = 0x40;
	assert(mitee_from_params(&tee, out, 1, src, true) == 0);
	assert(out[0].u.memref.shm_offs == 0x1200000010ULL);
	assert(shm.refcount.refs == 2);
	mitee_params_put(out, 1);
	assert(shm.refcount.refs == 1);
	reg_clear(&tee);
}

static void test_from_params_prefix_cleanup(void)
{
	struct mitee_tee tee;
	struct tee_shm shm1, shm2;
	struct optee_msg_param src[2];
	struct tee_param out[2];

	reset_counts();
	reg_init(&tee);
	shm_init(&shm1, 0x1000, 0, NULL, 0x10, 0);
	shm_init(&shm2, 0x1000, 0, NULL, 0x20, 0);
	reg_add(&tee, &shm1, true, 1);
	reg_add(&tee, &shm2, true, 2);
	memset(src, 0, sizeof(src));
	memset(out, 0, sizeof(out));

	src[0].attr = 7;
	src[0].u.fmem.internal_offs = 0x10;
	src[0].u.fmem.offs_low = 0x10;
	src[0].u.fmem.size = 0x20;
	src[0].u.fmem.global_id = 1;
	src[1].attr = 7;
	src[1].u.fmem.internal_offs = 0x21; /* mismatch on shm2 */
	src[1].u.fmem.offs_low = 0;
	src[1].u.fmem.size = 0x20;
	src[1].u.fmem.global_id = 2;
	assert(mitee_from_params(&tee, out, 2, src, true) == -EINVAL);
	assert(put_calls == 2);
	assert(shm1.refcount.refs == 1);
	assert(shm2.refcount.refs == 1);
	reg_clear(&tee);
}

static void test_from_params_pointer(void)
{
	struct mitee_tee tee;
	struct tee_shm shm;
	struct optee_msg_param src[2];
	struct tee_param out[2];

	reset_counts();
	reg_init(&tee);
	shm_init(&shm, 0x1000, 0x80000000ULL, NULL, 0, 0);
	reg_add(&tee, &shm, false, 0);
	memset(src, 0, sizeof(src));
	memset(out, 0, sizeof(out));

	src[0].attr = 9;
	src[0].u.value.a = 0x80000011ULL;
	src[0].u.value.b = 0x20;
	src[0].u.value.c = (u64)(unsigned long)&shm;
	src[1].attr = 11;
	src[1].u.value.a = 0x80000022ULL;
	src[1].u.value.b = 0x30;
	src[1].u.value.c = (u64)(unsigned long)&shm;
	assert(mitee_from_params(&tee, out, 2, src, true) == 0);
	assert(out[0].attr == 5);
	assert(out[0].u.memref.shm_offs == 0x11);
	assert(out[0].u.memref.size == 0x20);
	assert(out[0].u.memref.shm == &shm);
	assert(out[1].attr == 7);
	assert(out[1].u.memref.shm_offs == 0x22);
	assert(out[1].u.memref.size == 0x30);
	assert(out[1].u.memref.shm == &shm);
	assert(shm.refcount.refs == 3);
	mitee_params_put(out, 2);
	assert(put_calls == 2);
	assert(shm.refcount.refs == 1);

	/* physical address below shm paddr */
	put_calls = 0;
	src[0].u.value.a = 0x7fffffffULL;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	assert(put_calls == 1);
	assert(shm.refcount.refs == 1);

	/* tee_shm_get_pa failure when shm->size == 0 */
	put_calls = 0;
	shm.size = 0;
	src[0].u.value.a = 0x80000000ULL;
	assert(mitee_from_params(&tee, out, 1, src, true) == -EINVAL);
	assert(put_calls == 1);
	reg_clear(&tee);
}

static void test_from_params_null_shm(void)
{
	struct mitee_tee tee;
	struct optee_msg_param src[1];
	struct tee_param out[1];

	reg_init(&tee);
	memset(src, 0, sizeof(src));
	memset(out, 0, sizeof(out));

	src[0].attr = 11;
	src[0].u.value.a = 0x1234;
	src[0].u.value.b = 0x55;
	src[0].u.value.c = 0;
	assert(mitee_from_params(&tee, out, 1, src, true) == 0);
	assert(out[0].attr == 7);
	assert(out[0].u.memref.shm == NULL);
	assert(out[0].u.memref.shm_offs == 0);
	assert(out[0].u.memref.size == 0x55);

	memset(&out, 0, sizeof(out));
	src[0].attr = 7;
	src[0].u.fmem.global_id = ~0ULL;
	src[0].u.fmem.size = 0x66;
	assert(mitee_from_params(&tee, out, 1, src, true) == 0);
	assert(out[0].attr == 7);
	assert(out[0].u.memref.shm == NULL);
	assert(out[0].u.memref.shm_offs == 0);
	assert(out[0].u.memref.size == 0x66);
	reg_clear(&tee);
}

static void test_from_params_user(void)
{
	struct mitee_tee tee;
	struct tee_shm shm;
	struct optee_msg_param src[1];
	struct tee_param out[1];

	reset_counts();
	reg_init(&tee);
	shm_init(&shm, 0x1000, 0x9000, NULL, 0x80, TEE_SHM_DYNAMIC);
	shm.sec_world_id = 0xabcdef;
	memset(src, 0, sizeof(src));

	/* value params */
	memset(out, 0, sizeof(out));
	out[0].attr = 1;
	src[0].attr = 1;
	src[0].u.value.a = 0x123;
	src[0].u.value.b = 0x456;
	src[0].u.value.c = 0x789;
	assert(mitee_from_params(&tee, out, 1, src, false) == 0);
	assert(out[0].u.value.a == 0x123);
	assert(out[0].u.value.b == 0x456);
	assert(out[0].u.value.c == 0x789);

	memset(out, 0, sizeof(out));
	out[0].attr = 1;
	src[0].attr = 2;
	assert(mitee_from_params(&tee, out, 1, src, false) == -EINVAL);

	/* dynamic memref: attr 7 stays 7, fields from fmem */
	memset(out, 0, sizeof(out));
	memset(src, 0, sizeof(src));
	out[0].attr = 7;
	out[0].u.memref.shm = &shm;
	src[0].attr = 7;
	src[0].u.fmem.offs_low = 0x10;
	src[0].u.fmem.internal_offs = 0x80;
	src[0].u.fmem.size = 0x40;
	src[0].u.fmem.global_id = 0xabcdef;
	assert(mitee_from_params(&tee, out, 1, src, false) == 0);
	assert(out[0].attr == 7);
	assert(out[0].u.memref.shm_offs == 0x10);
	assert(out[0].u.memref.size == 0x40);
	assert(out[0].u.memref.shm == &shm);
	assert(put_calls == 0);

	/* sec_world_id mismatch */
	src[0].u.fmem.global_id = 0x123;
	assert(mitee_from_params(&tee, out, 1, src, false) == -EINVAL);

	/* wrong attr for dynamic shm */
	src[0].u.fmem.global_id = 0xabcdef;
	src[0].attr = 11;
	assert(mitee_from_params(&tee, out, 1, src, false) == -EINVAL);

	/* non-dynamic memref: expected optee attr is 11 */
	shm.flags = 0;
	shm.paddr = 0x9000;
	memset(out, 0, sizeof(out));
	memset(src, 0, sizeof(src));
	out[0].attr = 7;
	out[0].u.memref.shm = &shm;
	src[0].attr = 11;
	src[0].u.value.a = 0x9020;
	src[0].u.value.b = 0x30;
	src[0].u.value.c = (u64)(unsigned long)&shm;
	assert(mitee_from_params(&tee, out, 1, src, false) == 0);
	assert(out[0].attr == 7);
	assert(out[0].u.memref.shm_offs == 0x20);
	assert(out[0].u.memref.size == 0x30);
	assert(out[0].u.memref.shm == &shm);

	/* non-dynamic shm requires optee attr 11, not 7 */
	src[0].attr = 7;
	assert(mitee_from_params(&tee, out, 1, src, false) == -EINVAL);

	/* null shm: tee attr 7 maps to optee attr 11 with c=0 */
	memset(out, 0, sizeof(out));
	memset(src, 0, sizeof(src));
	out[0].attr = 7;
	out[0].u.memref.shm = NULL;
	src[0].attr = 11;
	src[0].u.value.b = 0x30;
	src[0].u.value.c = 0;
	assert(mitee_from_params(&tee, out, 1, src, false) == 0);
	assert(out[0].attr == 7);
	assert(out[0].u.memref.shm == NULL);
	assert(out[0].u.memref.shm_offs == 0);
	assert(out[0].u.memref.size == 0x30);
	reg_clear(&tee);
}

static void test_params_put(void)
{
	struct tee_shm sh1, sh2;
	struct tee_param p[5];
	u32 type;
	u8 put_types[] = { 5, 6, 7 };

	reset_counts();
	shm_init(&sh1, 0x100, 0, NULL, 0, 0);
	shm_init(&sh2, 0x100, 0, NULL, 0, 0);
	memset(p, 0, sizeof(p));
	p[0].attr = 1;
	p[0].u.memref.shm = &sh1;
	p[1].attr = 5;
	p[1].u.memref.shm = &sh1;
	p[2].attr = 6;
	p[2].u.memref.shm = NULL;
	p[3].attr = 0x105; /* low byte 5 is what the original checks */
	p[3].u.memref.shm = &sh2;
	p[4].attr = 11;
	p[4].u.memref.shm = &sh2;
	mitee_params_put(p, 5);
	assert(put_calls == 2);
	assert(put_last == &sh2);
	assert(sh1.refcount.refs == 0);
	assert(sh2.refcount.refs == 0);
	mitee_params_put(p, 0);
	assert(put_calls == 2);

	reset_counts();
	for (size_t i = 0; i < sizeof(put_types); i++) {
		shm_init(&sh1, 0x100, 0, NULL, 0, 0);
		memset(p, 0, sizeof(p));
		p[0].attr = put_types[i];
		p[0].u.memref.shm = &sh1;
		mitee_params_put(p, 1);
		assert(put_calls == (int)i + 1);
		assert(sh1.refcount.refs == 0);
	}
	for (type = 0; type <= 4; type++) {
		reset_counts();
		shm_init(&sh1, 0x100, 0, NULL, 0, 0);
		memset(p, 0, sizeof(p));
		p[0].attr = type;
		p[0].u.memref.shm = &sh1;
		mitee_params_put(p, 1);
		assert(put_calls == 0);
		assert(sh1.refcount.refs == 1);
	}
	reset_counts();
	for (type = 8; type <= 12; type++) {
		shm_init(&sh1, 0x100, 0, NULL, 0, 0);
		memset(p, 0, sizeof(p));
		p[0].attr = type;
		p[0].u.memref.shm = &sh1;
		mitee_params_put(p, 1);
		assert(put_calls == 0);
	}
}

static void test_rpc_i2c_header_and_validation(void)
{
	struct mitee_tee tee;
	struct test_arg arg;

	reg_init(&tee);
	memset(&arg, 0, sizeof(arg));
	arg.hdr.num_params = 3;
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);

	memset(&arg, 0, sizeof(arg));
	arg.hdr.num_params = 4;
	arg.params[0].attr = 1;
	arg.params[1].attr = 1;
	arg.params[2].attr = 7;
	/* param3 attr left 0 instead of 2 */
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	reg_clear(&tee);
}

static void test_rpc_i2c_success_paths(void)
{
	struct mitee_tee tee;
	struct tee_shm shm;
	struct test_arg arg;
	u8 buf[0x1000];

	/* 7-bit read (param0.a == 0) with non-dynamic shm -> tee_shm_get_va */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0x40, 0x20, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0);
	assert(adapter_gets == 1 && adapter_puts == 1);
	assert(get_nr == 5);
	assert(xfer_calls == 1 && last_adap == &fake_adap);
	assert(last_msg.addr == 0x50);
	assert(last_msg.flags == I2C_M_RD);
	assert(last_msg.len == 0x20);
	assert(last_msg.buf == buf + 0x40);
	assert(arg.params[3].attr == 2);
	assert(arg.params[3].u.value.a == 0x20);
	assert(arg.params[3].u.value.b == 0);
	assert(arg.params[3].u.value.c == 0);
	assert(put_calls == 1 && put_last == &shm);
	assert(shm.refcount.refs == 1);
	assert(vmap_calls == 0 && vunmap_calls == 0);
	reg_clear(&tee);

	/* 7-bit write (param0.a == 1) */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0x10, 0x8, 0x7f, 5, 1, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0);
	assert(last_msg.addr == 0x7f);
	assert(last_msg.flags == 0);
	assert(last_msg.len == 0x8);
	assert(last_msg.buf == buf + 0x10);
	assert(arg.params[3].u.value.a == 0x8);
	reg_clear(&tee);

	/* 10-bit read with dynamic shm -> vmap path */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0x100, TEE_SHM_DYNAMIC, NULL, 0x2000);
	shm.pages = (struct page **)(unsigned long)0xdeadbee0UL;
	shm.num_pages = 3;
	i2c_arg_setup(&arg, &shm, 0x42, 0x20, 0x80, 0x3ff, 5, 0, 1);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0);
	assert(last_msg.addr == 0x3ff);
	assert(last_msg.flags == (I2C_M_TEN | I2C_M_RD));
	assert(last_msg.len == 0x80);
	assert(last_msg.buf == (void *)(fake_vmap_buf + 0x100 + 0x20));
	assert(vmap_calls == 1 && vunmap_calls == 1);
	assert(seen_vmap_pages == shm.pages);
	assert(seen_vmap_count == 3);
	assert(seen_vmap_flags == VM_MAP);
	assert(seen_vmap_prot == PAGE_KERNEL);
	assert(arg.params[3].u.value.a == 0x80);
	assert(shm.refcount.refs == 1);
	reg_clear(&tee);

	/* 10-bit write with dynamic shm */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0x10, TEE_SHM_DYNAMIC, NULL, 0x2000);
	shm.pages = (struct page **)(unsigned long)0x12345000UL;
	shm.num_pages = 2;
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x155, 5, 1, 1);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0);
	assert(last_msg.addr == 0x155);
	assert(last_msg.flags == I2C_M_TEN);
	assert(last_msg.buf == (void *)(fake_vmap_buf + 0x10));
	assert(vmap_calls == 1 && vunmap_calls == 1);
	reg_clear(&tee);
}

static void test_rpc_i2c_validation_failures(void)
{
	struct mitee_tee tee;
	struct tee_shm shm;
	struct test_arg arg;
	u8 buf[0x2000];

	/* param0.a > 1 */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 5, 2, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && adapter_puts == 0);
	assert(put_calls == 1 && shm.refcount.refs == 1);
	reg_clear(&tee);

	/* param0.b has bit 31 set */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 0x80000000ULL, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && put_calls == 1);
	reg_clear(&tee);

	/* param1.a > 1 */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 5, 0, 2);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && put_calls == 1);
	reg_clear(&tee);

	/* zero length */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && put_calls == 1);
	reg_clear(&tee);

	/* 64k length */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, 0x20000);
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10000, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && put_calls == 1);
	reg_clear(&tee);

	/* 7-bit address too large */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 128, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && put_calls == 1);
	reg_clear(&tee);

	/* 10-bit address too large */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 1024, 5, 0, 1);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 0 && put_calls == 1);
	reg_clear(&tee);

	/* null shm (type 7 with global id ~0) */
	{
		struct optee_msg_param nullparam = {};

		reset_counts();
		reg_init(&tee);
		memset(&arg, 0, sizeof(arg));
		arg.hdr.num_params = 4;
		arg.params[0].attr = 1;
		arg.params[0].u.value.b = 5;
		arg.params[0].u.value.c = 0x50;
		arg.params[1].attr = 1;
		arg.params[2].attr = 7;
		arg.params[2].u.fmem.size = 0x10;
		arg.params[2].u.fmem.global_id = ~0ULL;
		arg.params[3].attr = 2;
		nullparam.attr = 7;
		assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
		assert(adapter_gets == 0 && put_calls == 0);
		reg_clear(&tee);
		(void)nullparam;
	}
}

static void test_rpc_i2c_backend_failures(void)
{
	struct mitee_tee tee;
	struct tee_shm shm;
	struct test_arg arg;
	u8 buf[0x2000];

	/* adapter not found */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 6, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF000Au);
	assert(adapter_gets == 1 && adapter_puts == 0);
	assert(xfer_calls == 0 && put_calls == 1);
	assert(shm.refcount.refs == 1);
	reg_clear(&tee);

	/* 10-bit unsupported by adapter */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	fake_functionality = I2C_FUNC_I2C;
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 5, 0, 1);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF000Au);
	assert(adapter_gets == 1 && adapter_puts == 1);
	assert(xfer_calls == 0 && put_calls == 1);
	assert(shm.refcount.refs == 1);
	reg_clear(&tee);

	/* tee_shm_get_va failure */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, NULL, sizeof(buf));
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF0006u);
	assert(adapter_gets == 1 && adapter_puts == 1);
	assert(xfer_calls == 0 && put_calls == 1);
	reg_clear(&tee);

	/* vmap failure */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0x10, TEE_SHM_DYNAMIC, NULL, 0x2000);
	shm.pages = (struct page **)(unsigned long)0x1000UL;
	shm.num_pages = 1;
	fake_vmap_fail = 1;
	i2c_arg_setup(&arg, &shm, 0x42, 0, 0x10, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF000Cu);
	assert(vmap_calls == 1 && vunmap_calls == 0);
	assert(adapter_gets == 1 && adapter_puts == 1);
	assert(put_calls == 1 && shm.refcount.refs == 1);
	reg_clear(&tee);

	/* transfer failure */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0, 0, buf, sizeof(buf));
	xfer_ret = 0;
	i2c_arg_setup(&arg, &shm, 0x42, 0x10, 0x20, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF000Eu);
	assert(xfer_calls == 1 && adapter_puts == 1);
	assert(put_calls == 1 && shm.refcount.refs == 1);
	assert(arg.params[3].u.value.a == 0);
	assert(arg.params[3].u.value.b == 0);
	assert(arg.params[3].u.value.c == 0);
	reg_clear(&tee);

	/* transfer failure on vmap path still unmaps */
	reset_counts();
	i2c_env(&tee, &shm, 0x42, 0x10, TEE_SHM_DYNAMIC, NULL, 0x2000);
	shm.pages = (struct page **)(unsigned long)0x2000UL;
	shm.num_pages = 1;
	xfer_ret = -5;
	i2c_arg_setup(&arg, &shm, 0x42, 0x10, 0x20, 0x50, 5, 0, 0);
	assert(mitee_rpc_i2c(&tee, &arg.hdr) == 0xFFFF000Eu);
	assert(vmap_calls == 1 && vunmap_calls == 1);
	assert(put_calls == 1);
	reg_clear(&tee);
}

int main(void)
{
	fake_algo.functionality = fake_functionality_fn;
	fake_adap.algo = &fake_algo;

	assert(offsetof(struct optee_msg_arg, params) == 32);
	assert(offsetof(struct test_arg, params) == 32);
	assert(sizeof(struct optee_msg_param) == 32);
	assert(sizeof(struct tee_param) == 32);
	assert(sizeof(struct i2c_msg) == 16);

	test_from_params_values();
	test_from_params_handle();
	test_from_params_prefix_cleanup();
	test_from_params_pointer();
	test_from_params_null_shm();
	test_from_params_user();
	test_params_put();
	test_rpc_i2c_header_and_validation();
	test_rpc_i2c_success_paths();
	test_rpc_i2c_validation_failures();
	test_rpc_i2c_backend_failures();

	printf("host params/i2c tests: ALL PASS\n");
	return 0;
}
