#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/sched.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/scatterlist.h>
#include "mitee_memory.h"
#include "mitee_params.h"
#include "mitee_tee.h"

u32 mitee_secure_memory_callback(void *data,
				 struct optee_msg_param_value *value,
				 void *buffer, u32 size, void *out);

#define ERR_INVALID	0xFFFF0006U
#define ERR_NOMEM	0xFFFF000CU
#define ERR_OPERATION	0xFFFF000EU

struct task_struct hosttest_current;

/* ---- allocation hooks -------------------------------------------------- */

static int alloc_calls, alloc_fail_at;
int hosttest_alloc_fail(void)
{
	alloc_calls++;
	return alloc_fail_at && alloc_calls == alloc_fail_at;
}

static int sg_alloc_fail_flag, sg_free_calls;
int hosttest_sg_alloc_fail(void) { return sg_alloc_fail_flag; }
void hosttest_sg_free_hook(struct sg_table *sgt)
{
	(void)sgt;
	sg_free_calls++;
}

static int page_alloc_calls, page_alloc_fail_at;
static int page_free_calls, page_live;
static unsigned long page_paddr_base = 0x20000;
static unsigned long page_paddr_stride = 0x1000;
static struct page *live_pages[20000];
static int live_page_count;

struct page *hosttest_alloc_page(unsigned int gfp)
{
	struct page *p;
	unsigned long paddr;

	(void)gfp;
	page_alloc_calls++;
	if (page_alloc_fail_at && page_alloc_calls == page_alloc_fail_at)
		return NULL;
	p = calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	paddr = page_paddr_base + (unsigned long)(page_alloc_calls - 1) *
		page_paddr_stride;
	p->paddr = paddr;
	p->refcount = 1;
	if (live_page_count < (int)(sizeof(live_pages) / sizeof(live_pages[0])))
		live_pages[live_page_count++] = p;
	page_live++;
	return p;
}

void hosttest_put_page(struct page *p)
{
	int i;

	if (!p)
		return;
	if (p->refcount > 0)
		p->refcount--;
	if (p->refcount)
		return;
	for (i = 0; i < live_page_count; i++) {
		if (live_pages[i] == p) {
			live_pages[i] = live_pages[--live_page_count];
			break;
		}
	}
	page_free_calls++;
	page_live--;
	free(p);
}

/* ---- external function stubs ------------------------------------------ */

static int tee_calls;

int mitee_tee_call(struct mitee_tee *tee, void *args, size_t size)
{
	(void)tee;
	(void)args;
	(void)size;
	tee_calls++;
	return 0;
}

static int vmid_calls, vmid_fail_at;
static u32 vmid_names[4];
static u16 vmid_vals[4];

int ghd_rm_get_vmid(u32 vm_name, u16 *vmid)
{
	int idx = vmid_calls;

	vmid_calls++;
	if (idx < 4)
		vmid_names[idx] = vm_name;
	if (vmid_fail_at && vmid_calls == vmid_fail_at)
		return -EIO;
	if (!vmid)
		return -EINVAL;
	if (vm_name == GH_PRIMARY_VM)
		*vmid = 7;
	else if (vm_name == GH_TRUSTED_VM)
		*vmid = 9;
	else
		*vmid = 11;
	if (idx < 4)
		vmid_vals[idx] = *vmid;
	return 0;
}

static int reclaim_calls, reclaim_ret;
static u32 reclaim_last_handle;
static u8 reclaim_last_flags;

int ghd_rm_mem_reclaim(u32 handle, u8 flags)
{
	reclaim_calls++;
	reclaim_last_handle = handle;
	reclaim_last_flags = flags;
	return reclaim_ret;
}

int ghd_rm_mem_share(u8 mem_type, u8 flags, u32 label, void *acl_desc,
		     void *sgl_desc, void *mem_attr_desc, u32 *handle)
{
	(void)mem_type;
	(void)flags;
	(void)label;
	(void)acl_desc;
	(void)sgl_desc;
	(void)mem_attr_desc;
	(void)handle;
	return 0;
}

static int lend_calls, lend_ret;
static u32 lend_handle_out;
static u8 lend_mem_type, lend_flags;
static u32 lend_label;
static void *lend_attr;
static u8 last_acl[64], last_sgl[512];
static size_t last_acl_len, last_sgl_len;

int ghd_rm_mem_lend(u8 mem_type, u8 flags, u32 label, void *acl_desc,
		    void *sgl_desc, void *mem_attr_desc, u32 *handle)
{
	u32 n;

	lend_calls++;
	lend_mem_type = mem_type;
	lend_flags = flags;
	lend_label = label;
	lend_attr = mem_attr_desc;
	memset(last_acl, 0, sizeof(last_acl));
	memset(last_sgl, 0, sizeof(last_sgl));
	last_acl_len = last_sgl_len = 0;
	if (acl_desc) {
		memcpy(&n, acl_desc, sizeof(n));
		last_acl_len = 8;
		if (4 + (size_t)n * 4 < last_acl_len)
			last_acl_len = 4 + (size_t)n * 4;
		memcpy(last_acl, acl_desc, last_acl_len);
	}
	if (sgl_desc) {
		memcpy(&n, sgl_desc, sizeof(n));
		last_sgl_len = 8 + (size_t)n * 16;
		if (last_sgl_len > sizeof(last_sgl))
			last_sgl_len = sizeof(last_sgl);
		memcpy(last_sgl, sgl_desc, last_sgl_len);
	}
	if (lend_ret)
		return lend_ret;
	if (!handle)
		return -EINVAL;
	*handle = lend_handle_out;
	return 0;
}

static int hyp_calls, hyp_fail_at, hyp_ret;
static struct sg_table *hyp_last_table;
static u32 hyp_last_src[4];
static int hyp_last_sn;
static int hyp_last_dv[4], hyp_last_dp[4], hyp_last_dn;

int hyp_assign_table(struct sg_table *t, u32 *src, int sn, int *dv, int *dp,
		     int dn)
{
	int i;

	hyp_calls++;
	hyp_last_table = t;
	hyp_last_sn = sn;
	hyp_last_dn = dn;
	for (i = 0; i < sn && i < 4; i++)
		hyp_last_src[i] = src[i];
	for (i = 0; i < dn && i < 4; i++) {
		hyp_last_dv[i] = dv[i];
		hyp_last_dp[i] = dp[i];
	}
	if (hyp_fail_at && hyp_calls == hyp_fail_at)
		return hyp_ret;
	return 0;
}

static u16 rd16(const void *p)
{
	u16 v;

	memcpy(&v, p, sizeof(v));
	return v;
}

static u32 rd32(const void *p)
{
	u32 v;

	memcpy(&v, p, sizeof(v));
	return v;
}

static u64 rd64(const void *p)
{
	u64 v;

	memcpy(&v, p, sizeof(v));
	return v;
}

/* ---- fixture ----------------------------------------------------------- */

struct fixture {
	struct mitee_tee *tee;
};

static void reset_stubs(void)
{
	alloc_calls = alloc_fail_at = 0;
	sg_alloc_fail_flag = 0;
	sg_free_calls = 0;
	page_alloc_calls = page_alloc_fail_at = 0;
	page_free_calls = 0;
	page_live = 0;
	live_page_count = 0;
	page_paddr_base = 0x20000;
	page_paddr_stride = 0x1000;
	tee_calls = 0;
	vmid_calls = vmid_fail_at = 0;
	memset(vmid_names, 0, sizeof(vmid_names));
	memset(vmid_vals, 0, sizeof(vmid_vals));
	reclaim_calls = 0;
	reclaim_ret = 0;
	reclaim_last_handle = 0;
	reclaim_last_flags = 0;
	lend_calls = 0;
	lend_ret = 0;
	lend_handle_out = 0x55667788;
	lend_mem_type = lend_flags = 0;
	lend_label = 0;
	lend_attr = NULL;
	memset(last_acl, 0, sizeof(last_acl));
	memset(last_sgl, 0, sizeof(last_sgl));
	last_acl_len = last_sgl_len = 0;
	hyp_calls = hyp_fail_at = hyp_ret = 0;
	hyp_last_table = NULL;
	hyp_last_sn = hyp_last_dn = 0;
	memset(hyp_last_src, 0, sizeof(hyp_last_src));
	memset(hyp_last_dv, 0, sizeof(hyp_last_dv));
	memset(hyp_last_dp, 0, sizeof(hyp_last_dp));
}

static void fixture_init(struct fixture *f)
{
	memset(f, 0, sizeof(*f));
	f->tee = calloc(1, sizeof(*f->tee));
	assert(f->tee);
	f->tee->published = true;
	f->tee->owner.control.peer_name = GH_TRUSTED_VM;
	assert(mitee_memory_init(f->tee) == 0);
}

static void fixture_free(struct fixture *f)
{
	assert(list_empty(&f->tee->memory.entries));
	assert(mitee_memory_close(&f->tee->memory) == 0);
	free(f->tee);
	memset(f, 0, sizeof(*f));
}

static inline struct mitee_memory *first_mem(struct fixture *f)
{
	return list_first_entry(&f->tee->memory.entries, struct mitee_memory,
				link);
}

static u32 call_cb(struct fixture *f, struct optee_msg_param_value *value)
{
	return mitee_secure_memory_callback(f->tee, value, NULL, 0, NULL);
}

static void unlink_and_free(struct fixture *f, struct mitee_memory *mem)
{
	(void)f;
	list_del(&mem->link);
	mitee_memory_free(mem);
}

static void test_validation(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 1 };

	fixture_init(&f);
	reset_stubs();

	assert(call_cb(&f, NULL) == ERR_INVALID);
	v = (struct optee_msg_param_value){ 0, 1, 1 };
	assert(call_cb(&f, &v) == ERR_INVALID);
	v = (struct optee_msg_param_value){ 2, 0, 1 };
	assert(call_cb(&f, &v) == ERR_INVALID);
	v = (struct optee_msg_param_value){ 0, 0, 1 };
	f.tee->published = false;
	assert(call_cb(&f, &v) == ERR_INVALID);
	f.tee->published = true;
	f.tee->memory.closed = true;
	assert(call_cb(&f, &v) == ERR_INVALID);
	f.tee->memory.closed = false;
	assert(alloc_calls == 0 && page_alloc_calls == 0);
	assert(hyp_calls == 0 && lend_calls == 0 && vmid_calls == 0);

	/* size validation for op 0 */
	v = (struct optee_msg_param_value){ 0, 0, 0 };
	assert(call_cb(&f, &v) == ERR_INVALID);
	v = (struct optee_msg_param_value){ 0, 0, 0x4000001ULL };
	assert(call_cb(&f, &v) == ERR_INVALID);
	v = (struct optee_msg_param_value){ 0, 0, ~0ULL };
	assert(call_cb(&f, &v) == ERR_INVALID);
	assert(alloc_calls == 0 && page_alloc_calls == 0);

	/* release with zero handle and empty registry */
	v = (struct optee_msg_param_value){ 1, 0, 0 };
	assert(call_cb(&f, &v) == ERR_INVALID);
	v = (struct optee_msg_param_value){ 1, 0, 1 };
	assert(call_cb(&f, &v) == ERR_INVALID);
	assert(reclaim_calls == 0 && hyp_calls == 0);

	fixture_free(&f);
}

static void test_alloc_failures(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 4097 };

	fixture_init(&f);

	/* mem kzalloc fails */
	reset_stubs();
	alloc_fail_at = 1;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(alloc_calls == 1 && page_alloc_calls == 0);
	assert(sg_free_calls == 0 && list_empty(&f.tee->memory.entries));
	assert(hyp_calls == 0 && lend_calls == 0);

	/* pages array kzalloc fails */
	reset_stubs();
	alloc_fail_at = 2;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(alloc_calls == 2 && page_alloc_calls == 0);
	assert(sg_free_calls == 0 && list_empty(&f.tee->memory.entries));

	/* second page allocation fails; first page released */
	reset_stubs();
	page_alloc_fail_at = 2;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(alloc_calls == 2 && page_alloc_calls == 2);
	assert(page_free_calls == 1 && page_live == 0);
	assert(sg_free_calls == 1 && list_empty(&f.tee->memory.entries));
	assert(hyp_calls == 0 && lend_calls == 0);

	/* sg allocation fails */
	reset_stubs();
	sg_alloc_fail_flag = 1;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(page_alloc_calls == 2 && page_live == 0);
	assert(sg_free_calls == 1 && list_empty(&f.tee->memory.entries));
	assert(vmid_calls == 0);

	/* self vmid lookup fails */
	reset_stubs();
	vmid_fail_at = 1;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(vmid_calls == 1 && page_live == 0 && sg_free_calls == 1);
	assert(list_empty(&f.tee->memory.entries));

	/* peer vmid lookup fails */
	reset_stubs();
	vmid_fail_at = 2;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(vmid_calls == 2 && page_live == 0 && sg_free_calls == 1);
	assert(list_empty(&f.tee->memory.entries));

	/* acl allocation fails: sgl is still allocated (4 allocations) */
	reset_stubs();
	alloc_fail_at = 3;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(alloc_calls == 4 && page_alloc_calls == 2);
	assert(page_live == 0 && sg_free_calls == 1);
	assert(hyp_calls == 0 && lend_calls == 0);
	assert(list_empty(&f.tee->memory.entries));

	/* sgl allocation fails */
	reset_stubs();
	alloc_fail_at = 4;
	assert(call_cb(&f, &v) == ERR_NOMEM);
	assert(alloc_calls == 4 && page_live == 0 && sg_free_calls == 1);
	assert(hyp_calls == 0 && lend_calls == 0);
	assert(list_empty(&f.tee->memory.entries));

	fixture_free(&f);
}

static void test_alloc_success_and_release(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 4097 };
	struct mitee_memory *mem;
	u32 handle;

	fixture_init(&f);
	reset_stubs();
	lend_handle_out = 0x55667788;

	assert(call_cb(&f, &v) == 0);
	assert(v.a == 0x55667788 && v.b == 4097 && v.c == 4097);
	assert(alloc_calls == 4 && page_alloc_calls == 2 && page_live == 2);
	assert(vmid_calls == 2);
	assert(vmid_names[0] == GH_PRIMARY_VM && vmid_names[1] == GH_TRUSTED_VM);
	assert(vmid_vals[0] == 7 && vmid_vals[1] == 9);
	assert(hyp_calls == 1 && lend_calls == 1);
	assert(sg_free_calls == 0 && reclaim_calls == 0);
	assert(!list_empty(&f.tee->memory.entries));

	mem = first_mem(&f);
	assert(mem->count == 2);
	assert(mem->handle == 0x55667788);
	assert(mem->self_vmid == 7 && mem->peer_vmid == 9);
	assert(mem->registered == 1 && mem->retired == 1);
	assert(mem->release_folio == 1 && mem->assigned == 1 && mem->shared == 1);
	assert(!mem->notify && !mem->uncertain && !mem->rpc_owned);
	assert(mem->sg.nents == 1);
	assert(hyp_last_table == &mem->sg);
	assert(hyp_last_sn == 1 && hyp_last_src[0] == 7);
	assert(hyp_last_dn == 1 && hyp_last_dv[0] == 9 && hyp_last_dp[0] == 7);

	assert(lend_mem_type == 0 && lend_flags == 0 && lend_label == 0);
	assert(lend_attr == NULL);
	assert(last_acl_len == 8);
	assert(rd32(last_acl + 0) == 1);
	assert(rd16(last_acl + 4) == 9);
	assert(last_acl[6] == 7);
	assert(last_acl[7] == 0);
	assert(last_sgl_len == 8 + 16);
	assert(rd32(last_sgl + 0) == 1);
	assert(rd16(last_sgl + 4) == 0);
	assert(rd64(last_sgl + 6) == 0x20000);
	assert(rd64(last_sgl + 14) == 8192);

	handle = mem->handle;

	/* high bits in value->c must not match a 32-bit handle */
	v = (struct optee_msg_param_value){ 1, 0, ((u64)handle) | (1ULL << 32) };
	assert(call_cb(&f, &v) == ERR_INVALID);
	assert(!list_empty(&f.tee->memory.entries) && page_live == 2);

	/* release succeeds: ghd reclaim then peer-only hyp assign back to self */
	v = (struct optee_msg_param_value){ 1, 0, handle };
	assert(call_cb(&f, &v) == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(page_live == 0 && page_free_calls == 2);
	assert(sg_free_calls == 1);
	assert(reclaim_calls == 1);
	assert(reclaim_last_handle == handle && reclaim_last_flags == 0);
	assert(hyp_calls == 2);
	assert(hyp_last_sn == 1 && hyp_last_src[0] == 9);
	assert(hyp_last_dn == 1 && hyp_last_dv[0] == 7 && hyp_last_dp[0] == 7);

	fixture_free(&f);
}

static void test_noncontiguous_sgl(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 8192 };
	struct mitee_memory *mem;

	fixture_init(&f);
	reset_stubs();
	page_paddr_base = 0x40000;
	page_paddr_stride = 0x10000;
	lend_handle_out = 0x12345678;

	assert(call_cb(&f, &v) == 0);
	mem = first_mem(&f);
	assert(mem->sg.nents == 2);
	assert(last_sgl_len == 8 + 32);
	assert(rd32(last_sgl + 0) == 2);
	assert(rd64(last_sgl + 6) == 0x40000);
	assert(rd64(last_sgl + 14) == 4096);
	assert(rd64(last_sgl + 22) == 0x50000);
	assert(rd64(last_sgl + 30) == 4096);

	v = (struct optee_msg_param_value){ 1, 0, mem->handle };
	assert(call_cb(&f, &v) == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(page_live == 0 && sg_free_calls == 1);

	fixture_free(&f);
}

static void test_hyp_failures(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 4097 };
	struct mitee_memory *mem;

	fixture_init(&f);

	/* assign failure other than -99: full cleanup */
	reset_stubs();
	hyp_fail_at = 1;
	hyp_ret = -EIO;
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(hyp_calls == 1 && lend_calls == 0 && reclaim_calls == 0);
	assert(page_live == 0 && sg_free_calls == 1);
	assert(list_empty(&f.tee->memory.entries));
	assert(v.a == 0 && v.b == 0 && v.c == 4097);

	/* assign -99: retained uncertain entry, returned as operation error */
	reset_stubs();
	hyp_fail_at = 1;
	hyp_ret = -99;
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(hyp_calls == 1 && lend_calls == 0 && reclaim_calls == 0);
	assert(page_live == 2 && sg_free_calls == 0);
	assert(!list_empty(&f.tee->memory.entries));
	mem = first_mem(&f);
	assert(mem->uncertain == 1 && mem->registered == 1 && mem->retired == 1);
	assert(mem->release_folio == 1);
	assert(!mem->assigned && !mem->shared && mem->handle == 0);
	unlink_and_free(&f, mem);
	assert(list_empty(&f.tee->memory.entries));
	assert(page_live == 0 && sg_free_calls == 1);

	/* lend fails, reclaim succeeds: peer-only source, free all */
	reset_stubs();
	lend_ret = -EIO;
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(lend_calls == 1 && hyp_calls == 2 && reclaim_calls == 0);
	assert(hyp_last_sn == 1 && hyp_last_src[0] == 9);
	assert(hyp_last_dn == 1 && hyp_last_dv[0] == 7 && hyp_last_dp[0] == 7);
	assert(page_live == 0 && sg_free_calls == 1);
	assert(list_empty(&f.tee->memory.entries));

	/* lend fails, reclaim fails: entry retained */
	reset_stubs();
	lend_ret = -EIO;
	hyp_fail_at = 2;
	hyp_ret = -EIO;
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(lend_calls == 1 && hyp_calls == 2 && reclaim_calls == 0);
	assert(page_live == 2 && sg_free_calls == 0);
	mem = first_mem(&f);
	assert(mem->assigned == 1 && mem->shared == 0);
	assert(mem->release_folio == 1 && mem->registered == 1 &&
	       mem->retired == 1);
	unlink_and_free(&f, mem);
	assert(list_empty(&f.tee->memory.entries));
	assert(page_live == 0 && sg_free_calls == 1);

	fixture_free(&f);
}

static void test_release_failures_and_filter(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 4097 };
	struct mitee_memory *mem, *raw;
	u32 handle;

	fixture_init(&f);
	reset_stubs();

	/* non-release_folio entry with matching handle is ignored */
	raw = calloc(1, sizeof(*raw));
	assert(raw);
	raw->handle = 0x7777;
	raw->release_folio = false;
	list_add_tail(&raw->link, &f.tee->memory.entries);
	v = (struct optee_msg_param_value){ 1, 0, 0x7777 };
	assert(call_cb(&f, &v) == ERR_INVALID);
	assert(list_first_entry(&f.tee->memory.entries, struct mitee_memory,
				link) == raw);
	list_del(&raw->link);
	free(raw);

	/* uncertain entry makes reclaim return -99 -> operation error */
	raw = calloc(1, sizeof(*raw));
	assert(raw);
	raw->handle = 0x8888;
	raw->release_folio = true;
	raw->uncertain = true;
	list_add_tail(&raw->link, &f.tee->memory.entries);
	v = (struct optee_msg_param_value){ 1, 0, 0x8888 };
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(!list_empty(&f.tee->memory.entries));
	assert(page_live == 0 && hyp_calls == 0);
	list_del(&raw->link);
	free(raw);

	/* create entry, then fail ghd_rm_mem_reclaim on release */
	reset_stubs();
	lend_handle_out = 0xaaaa1111;
	v = (struct optee_msg_param_value){ 0, 0, 4097 };
	assert(call_cb(&f, &v) == 0);
	mem = first_mem(&f);
	handle = mem->handle;
	reclaim_ret = -EIO;
	v = (struct optee_msg_param_value){ 1, 0, handle };
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(!list_empty(&f.tee->memory.entries));
	assert(reclaim_calls == 1 && hyp_calls == 1);
	assert(mem->shared == 1 && mem->assigned == 1);
	assert(page_live == 2);

	/* retry succeeds after stub recovers */
	reclaim_ret = 0;
	assert(call_cb(&f, &v) == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(reclaim_calls == 2 && hyp_calls == 2);
	assert(page_live == 0 && sg_free_calls == 1);

	/* create entry, then fail hyp assign during release */
	reset_stubs();
	lend_handle_out = 0xbbbb2222;
	v = (struct optee_msg_param_value){ 0, 0, 4097 };
	assert(call_cb(&f, &v) == 0);
	mem = first_mem(&f);
	handle = mem->handle;
	hyp_fail_at = 2;
	hyp_ret = -EIO;
	v = (struct optee_msg_param_value){ 1, 0, handle };
	assert(call_cb(&f, &v) == ERR_OPERATION);
	assert(!list_empty(&f.tee->memory.entries));
	assert(reclaim_calls == 1 && hyp_calls == 2);
	assert(mem->shared == 0 && mem->assigned == 1);
	assert(page_live == 2);

	/* retry: no second RM reclaim, assign succeeds and frees */
	hyp_fail_at = 0;
	assert(call_cb(&f, &v) == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(reclaim_calls == 1 && hyp_calls == 3);
	assert(page_live == 0 && sg_free_calls == 1);

	fixture_free(&f);
}

static void test_max_size_boundary(void)
{
	struct fixture f;
	struct optee_msg_param_value v = { 0, 0, 0x4000000ULL };
	struct mitee_memory *mem;

	fixture_init(&f);
	reset_stubs();
	lend_handle_out = 0xcccc3333;

	assert(call_cb(&f, &v) == 0);
	mem = first_mem(&f);
	assert(mem->count == 0x4000000ULL >> 12);
	assert(v.a == 0xcccc3333 && v.b == 0x4000000ULL);
	v = (struct optee_msg_param_value){ 1, 0, mem->handle };
	assert(call_cb(&f, &v) == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(page_live == 0);

	fixture_free(&f);
}

int main(void)
{
	test_validation();
	test_alloc_failures();
	test_alloc_success_and_release();
	test_noncontiguous_sgl();
	test_hyp_failures();
	test_release_failures_and_filter();
	test_max_size_boundary();
	printf("host secure memory tests: ALL PASS\n");
	return 0;
}
