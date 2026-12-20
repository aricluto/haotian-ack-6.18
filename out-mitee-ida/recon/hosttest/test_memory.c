#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/sched.h>
#include <linux/mm.h>
#include "mitee_memory.h"
#include "mitee_tee.h"

/* ---- platform hooks ---------------------------------------------------- */

struct task_struct hosttest_current;

static int alloc_calls, alloc_fail_at;
int hosttest_alloc_fail(void)
{
	alloc_calls++;
	return alloc_fail_at && alloc_calls == alloc_fail_at;
}

static int sg_alloc_fail_flag, sg_free_calls, sg_last_nents;
int hosttest_sg_alloc_fail(void) { return sg_alloc_fail_flag; }
void hosttest_sg_free_hook(struct sg_table *sgt)
{
	sg_free_calls++;
	sg_last_nents = (int)sgt->nents;
}

static int fake_virt_ok, fake_vmalloc_ok;
bool hosttest_virt_addr_valid(const void *addr)
{
	(void)addr;
	return fake_virt_ok;
}
bool hosttest_is_vmalloc_addr(const void *addr)
{
	(void)addr;
	return fake_vmalloc_ok;
}

/* ---- external function fakes ------------------------------------------ */

static int tee_calls, reclaim_calls, hyp_calls;
static int tee_call_ret, reclaim_ret, hyp_ret, hyp_fail_at, share_ret;
static int vmid_calls, vmid_fail_at;
static u32 vmid_names[4];
static u16 vmid_seq[4];

static int share_calls;
static u8 share_mem_type, share_flags;
static u32 share_label, share_handle_out;
static void *share_attr;
static u8 last_acl[32], last_sgl[256];
static size_t last_acl_len, last_sgl_len;

static struct sg_table *hyp_last_table;
static u32 hyp_last_src[4];
static int hyp_last_sn;
static int hyp_last_dv[4], hyp_last_dp[4], hyp_last_dn;

int mitee_tee_call(struct mitee_tee *tee, void *args, size_t size)
{
	(void)tee;
	(void)args;
	(void)size;
	tee_calls++;
	return tee_call_ret;
}

int ghd_rm_get_vmid(u32 vm_name, u16 *vmid)
{
	vmid_calls++;
	if (vmid_calls <= 4) {
		vmid_names[vmid_calls - 1] = vm_name;
		vmid_seq[vmid_calls - 1] = vmid ? *vmid : 0;
	}
	if (vmid_fail_at && vmid_calls == vmid_fail_at)
		return -EIO;
	if (!vmid)
		return -EINVAL;
	if (vm_name == GH_PRIMARY_VM)
		*vmid = 7;
	else if (vm_name == GH_TRUSTED_VM)
		*vmid = 9;
	else if (vm_name == GH_OEM_VM)
		*vmid = 11;
	else
		*vmid = 13;
	vmid_seq[vmid_calls - 1] = *vmid;
	return 0;
}

int ghd_rm_mem_reclaim(u32 handle, u8 flags)
{
	(void)handle;
	(void)flags;
	reclaim_calls++;
	return reclaim_ret;
}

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

int ghd_rm_mem_share(u8 mem_type, u8 flags, u32 label, void *acl_desc,
		     void *sgl_desc, void *mem_attr_desc, u32 *handle)
{
	u32 acl_n, sgl_n;

	share_calls++;
	share_mem_type = mem_type;
	share_flags = flags;
	share_label = label;
	share_attr = mem_attr_desc;
	memset(last_acl, 0, sizeof(last_acl));
	memset(last_sgl, 0, sizeof(last_sgl));
	last_acl_len = last_sgl_len = 0;
	if (acl_desc) {
		memcpy(&acl_n, acl_desc, sizeof(acl_n));
		last_acl_len = 4 + (size_t)acl_n * 4;
		if (last_acl_len > sizeof(last_acl))
			last_acl_len = sizeof(last_acl);
		memcpy(last_acl, acl_desc, last_acl_len);
	}
	if (sgl_desc) {
		memcpy(&sgl_n, sgl_desc, sizeof(sgl_n));
		last_sgl_len = 6 + (size_t)sgl_n * 16;
		if (last_sgl_len > sizeof(last_sgl))
			last_sgl_len = sizeof(last_sgl);
		memcpy(last_sgl, sgl_desc, last_sgl_len);
	}
	if (share_ret == 0) {
		if (!handle)
			return -EINVAL;
		*handle = share_handle_out;
	}
	return share_ret;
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

/* ---- fixtures ---------------------------------------------------------- */

struct fixture {
	struct mitee_tee *tee;
	struct tee_device *client_dev;
	struct tee_device *supp_dev;
	struct tee_context ctx;
	struct tee_shm shm;
};

static void reset_stubs(void)
{
	tee_calls = reclaim_calls = hyp_calls = 0;
	tee_call_ret = 0;
	reclaim_ret = 0;
	hyp_ret = 0;
	hyp_fail_at = 0;
	share_ret = 0;
	vmid_calls = 0;
	vmid_fail_at = 0;
	memset(vmid_names, 0, sizeof(vmid_names));
	memset(vmid_seq, 0, sizeof(vmid_seq));
	share_calls = 0;
	share_mem_type = share_flags = 0;
	share_label = 0;
	share_attr = NULL;
	share_handle_out = 0x11223344;
	last_acl_len = last_sgl_len = 0;
	memset(last_acl, 0, sizeof(last_acl));
	memset(last_sgl, 0, sizeof(last_sgl));
	hyp_last_table = NULL;
	hyp_last_sn = hyp_last_dn = 0;
	memset(hyp_last_src, 0, sizeof(hyp_last_src));
	memset(hyp_last_dv, 0, sizeof(hyp_last_dv));
	memset(hyp_last_dp, 0, sizeof(hyp_last_dp));
	alloc_calls = 0;
	alloc_fail_at = 0;
	sg_alloc_fail_flag = 0;
	sg_free_calls = 0;
	sg_last_nents = -1;
	fake_virt_ok = 0;
	fake_vmalloc_ok = 0;
}

static void fixture_init(struct fixture *f)
{
	memset(f, 0, sizeof(*f));
	f->tee = calloc(1, sizeof(*f->tee));
	assert(f->tee);
	f->tee->dev = calloc(1, sizeof(struct device));
	assert(f->tee->dev);
	f->tee->supplicant = NULL;
	f->tee->published = true;
	f->tee->owner.control.peer_name = GH_TRUSTED_VM;
	assert(mitee_memory_init(f->tee) == 0);
	f->client_dev = calloc(1, sizeof(*f->client_dev));
	f->supp_dev = calloc(1, sizeof(*f->supp_dev));
	assert(f->client_dev && f->supp_dev);
	f->client_dev->drvdata = f->tee;
	f->supp_dev->drvdata = f->tee;
	f->ctx.teedev = f->client_dev;
	memset(&f->shm, 0, sizeof(f->shm));
}

static void fixture_free(struct fixture *f)
{
	assert(mitee_memory_close(&f->tee->memory) == 0);
	free(f->tee->dev);
	free(f->client_dev);
	free(f->supp_dev);
	free(f->tee);
	memset(f, 0, sizeof(*f));
}

static int do_register(struct fixture *f, struct page **pages,
		       size_t num_pages, unsigned long start)
{
	return mitee_memory_register(&f->ctx, &f->shm, pages, num_pages, start);
}

static struct mitee_memory *first_mem(struct fixture *f)
{
	return list_first_entry(&f->tee->memory.entries, struct mitee_memory, link);
}

static void unlink_and_free_mem(struct fixture *f, struct mitee_memory *mem)
{
	mutex_lock(&f->tee->memory.lock);
	list_del(&mem->link);
	mutex_unlock(&f->tee->memory.lock);
	mitee_memory_free(mem);
}

/* ---- original regression test ----------------------------------------- */

static void test_existing(void)
{
	struct mitee_shm_registry reg = {};
	struct tee_shm shm1 = {}, shm2 = {};
	struct mitee_memory *m;
	struct mitee_vm_backing *b;

	reset_stubs();
	mutex_init(&reg.lock);
	INIT_LIST_HEAD(&reg.entries);
	INIT_LIST_HEAD(&reg.pending_vm);

	assert(mitee_memory_track(&reg, &shm1) == 0);
	assert(mitee_memory_track(&reg, &shm2) == 0);
	assert(!list_empty(&reg.entries));
	shm1.flags = 0;

	shm1.refcount.refs = 1;
	assert(mitee_memory_get(&reg, (u64)(unsigned long)&shm1, false) == &shm1);
	assert(shm1.refcount.refs == 2);
	mitee_memory_get(&reg, (u64)(unsigned long)&shm1, false);

	/* rpc add/take */
	m = container_of(reg.entries.next, struct mitee_memory, link);
	assert(mitee_memory_rpc_add(&reg, &shm1, 7) == 0);
	assert(mitee_memory_rpc_add(&reg, &shm1, 7) == -EINVAL);
	assert(mitee_memory_rpc_take(&reg, (u64)(unsigned long)&shm1, 8) == ERR_PTR(-EINVAL));
	assert(mitee_memory_rpc_take(&reg, (u64)(unsigned long)&shm1, 7) == &shm1);
	assert(mitee_memory_rpc_take(&reg, (u64)(unsigned long)&shm1, 7) == ERR_PTR(-EINVAL));

	/* untrack removes shm1 entry (not registered) */
	mitee_memory_untrack(&reg, &shm1);
	assert(mitee_memory_get(&reg, (u64)(unsigned long)&shm1, false) == ERR_PTR(-EINVAL));

	/* reclaim state machine */
	m = container_of(reg.entries.next, struct mitee_memory, link);
	reg.tee = calloc(1, sizeof(struct mitee_tee));
	((struct mitee_tee *)reg.tee)->dev = calloc(1, sizeof(struct device));
	m->notify = true;
	m->shared = true;
	m->assigned = true;
	m->self_vmid = 3;
	m->peer_vmid = 4;
	m->handle = 0x55;
	tee_calls = reclaim_calls = hyp_calls = 0;
	assert(mitee_memory_reclaim(&reg, m) == 0);
	assert(tee_calls == 1 && reclaim_calls == 1 && hyp_calls == 1);
	assert(!m->notify && !m->shared && !m->assigned);
	m->uncertain = true;
	assert(mitee_memory_reclaim(&reg, m) == -99);

	/* vm backing refcount */
	b = calloc(1, sizeof(*b));
	b->refs.refs = 2;
	b->addr = malloc(16);
	mitee_vm_backing_put(b);
	assert(b->refs.refs == 1);
	mitee_vm_backing_put(b);

	/* memory free via list */
	mitee_memory_untrack(&reg, &shm2);
	assert(list_empty(&reg.entries));
	free(((struct mitee_tee *)reg.tee)->dev);
	free(reg.tee);
}

/* ---- mitee_memory_register tests -------------------------------------- */

static void test_register_validation(void)
{
	struct fixture f;
	struct page pages[2];
	struct page *pagev[2] = { &pages[0], &pages[1] };
	unsigned long total = 2 * PAGE_SIZE;
	struct tee_device null_dev = {};

	fixture_init(&f);
	pages[0].refcount = 1;
	pages[1].refcount = 1;
	pages[0].paddr = 0x10000;
	pages[1].paddr = 0x11000;
	f.shm.offset = 0;
	f.shm.size = total;
	f.shm.flags = 0;
	fake_virt_ok = 1;
	reset_stubs();
	fake_virt_ok = 1;

	assert(mitee_memory_register(NULL, &f.shm, pagev, 2, 0x10000) == -EINVAL);
	f.ctx.teedev = NULL;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);
	f.ctx.teedev = &null_dev;
	null_dev.drvdata = NULL;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);
	f.ctx.teedev = f.client_dev;

	f.tee->supplicant = f.supp_dev;
	f.ctx.teedev = f.supp_dev;
	assert(do_register(&f, pagev, 2, 0x10000) == -EACCES);
	f.ctx.teedev = f.client_dev;
	f.tee->supplicant = NULL;

	assert(do_register(&f, NULL, 2, 0x10000) == -EINVAL);
	assert(do_register(&f, pagev, 0, 0x10000) == -EINVAL);
	assert(do_register(&f, pagev, (size_t)1 << 32, 0x10000) == -EINVAL);

	f.tee->published = false;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);
	f.tee->published = true;

	assert(mitee_memory_register(&f.ctx, NULL, pagev, 2, 0x10000) == -EINVAL);

	f.shm.offset = 4096;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);
	f.shm.offset = 4095;
	f.shm.size = total - 4095 + 1;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);
	f.shm.offset = 0;
	f.shm.size = total + 1;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);

	/* address validation: neither linear-map valid nor vmalloc */
	f.shm.size = total;
	fake_virt_ok = 0;
	fake_vmalloc_ok = 0;
	assert(do_register(&f, pagev, 2, 0x10000) == -EINVAL);

	/* user-mapped range validation */
	f.shm.flags = TEE_SHM_USER_MAPPED;
	hosttest_current.mm = NULL;
	assert(do_register(&f, pagev, 2, 0x400000) == -EINVAL);

	assert(alloc_calls == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(sg_free_calls == 0);
	assert(share_calls == 0 && hyp_calls == 0 && vmid_calls == 0);

	fixture_free(&f);
}

static void test_register_success_normal(void)
{
	struct fixture f;
	struct page pages[4];
	struct page *pagev[4] = { &pages[0], &pages[1], &pages[2], &pages[3] };
	struct mitee_memory *mem;
	unsigned long total = 4 * PAGE_SIZE;
	int i;

	fixture_init(&f);
	pages[0].paddr = 0x10000;
	pages[1].paddr = 0x11000;
	pages[2].paddr = 0x20000;
	pages[3].paddr = 0x21000;
	for (i = 0; i < 4; i++)
		pages[i].refcount = 1;

	f.shm.offset = 1000;
	f.shm.size = total - 1000;
	f.shm.flags = 0;
	reset_stubs();
	fake_virt_ok = 1;
	share_handle_out = 0xabcdef01;
	share_ret = 0;

	assert(do_register(&f, pagev, 4, 0x10000) == 0);
	assert(alloc_calls == 4);
	assert(vmid_calls == 2);
	assert(vmid_names[0] == GH_PRIMARY_VM);
	assert(vmid_names[1] == GH_TRUSTED_VM);
	assert(vmid_seq[0] == 7 && vmid_seq[1] == 9);

	assert(!list_empty(&f.tee->memory.entries));
	mem = first_mem(&f);
	assert(mem->registered == 1);
	assert(mem->assigned);
	assert(mem->shared);
	assert(mem->notify);
	assert(!mem->retired && !mem->uncertain && !mem->rpc_owned);
	assert(mem->handle == 0xabcdef01);
	assert(mem->shm == &f.shm);
	assert(mem->count == 4);
	assert(mem->self_vmid == 7 && mem->peer_vmid == 9);
	assert(mem->pages != pagev);
	assert(memcmp(mem->pages, pagev, sizeof(pagev)) == 0);
	assert(f.shm.sec_world_id == 0xabcdef01);
	for (i = 0; i < 4; i++)
		assert(pages[i].refcount == 2);

	assert(hyp_calls == 1);
	assert(hyp_last_table == &mem->sg);
	assert(hyp_last_sn == 1 && hyp_last_src[0] == 7);
	assert(hyp_last_dn == 2);
	assert(hyp_last_dv[0] == 7 && hyp_last_dv[1] == 9);
	assert(hyp_last_dp[0] == 6 && hyp_last_dp[1] == 6);

	assert(share_calls == 1);
	assert(share_mem_type == 0 && share_flags == 0 && share_label == 0);
	assert(share_attr == NULL);
	assert(last_acl_len == 12);
	assert(rd32(last_acl + 0) == 2);
	assert(rd16(last_acl + 4) == 7 && last_acl[6] == 6 && last_acl[7] == 0);
	assert(rd16(last_acl + 8) == 9 && last_acl[10] == 6 && last_acl[11] == 0);
	assert(last_sgl_len == 6 + 2 * 16);
	assert(rd32(last_sgl + 0) == 2);
	assert(rd16(last_sgl + 4) == 0);
	assert(rd64(last_sgl + 6) == 0x10000);
	assert(rd64(last_sgl + 14) == 2 * PAGE_SIZE);
	assert(rd64(last_sgl + 22) == 0x20000);
	assert(rd64(last_sgl + 30) == 2 * PAGE_SIZE);
	assert(mem->sg.nents == 2 && mem->sg.orig_nents == 2);

	/* unregister + processing the queued work frees everything */
	assert(mitee_memory_unregister(&f.ctx, &f.shm) == 0);
	assert(mem->shm == NULL && mem->retired && mem->registered == 1);
	mitee_memory_reclaim_work(&mem->work);
	assert(list_empty(&f.tee->memory.entries));
	assert(tee_calls == 1 && reclaim_calls == 1 && hyp_calls == 2);
	assert(sg_free_calls == 1);
	for (i = 0; i < 4; i++)
		assert(pages[i].refcount == 1);

	fixture_free(&f);
}

static void test_register_user_range(void)
{
	struct fixture f;
	struct page pages[2];
	struct page *pagev[2] = { &pages[0], &pages[1] };
	struct vm_area_struct vmas[2];
	struct mm_struct mm;
	struct mitee_memory *mem;

	fixture_init(&f);
	memset(vmas, 0, sizeof(vmas));
	vmas[0].vm_start = 0x400000;
	vmas[0].vm_end = 0x401000;
	vmas[0].vm_page_prot = 0;
	vmas[1].vm_start = 0x401000;
	vmas[1].vm_end = 0x402000;
	vmas[1].vm_page_prot = 0;
	memset(&mm, 0, sizeof(mm));
	mm.host_vmas = vmas;
	mm.host_nr_vmas = 2;
	hosttest_current.mm = &mm;
	pages[0].refcount = 1;
	pages[1].refcount = 1;
	pages[0].paddr = 0x50000;
	pages[1].paddr = 0x51000;
	f.shm.offset = 0;
	f.shm.size = 2 * PAGE_SIZE;
	f.shm.flags = TEE_SHM_USER_MAPPED;

	reset_stubs();
	fake_vmalloc_ok = 1; /* must be skipped for USER_MAPPED */
	assert(do_register(&f, pagev, 2, 0x400000) == 0);
	assert(share_calls == 1 && hyp_calls == 1);
	assert(pages[0].refcount == 2 && pages[1].refcount == 2);
	mem = first_mem(&f);
	assert(mem->registered == 1 && mem->assigned && mem->shared && mem->notify);
	unlink_and_free_mem(&f, mem);
	assert(list_empty(&f.tee->memory.entries));
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* partial coverage: gap after first VMA */
	reset_stubs();
	mm.host_nr_vmas = 1;
	assert(do_register(&f, pagev, 2, 0x400000) == -EINVAL);
	assert(alloc_calls == 0);
	assert(list_empty(&f.tee->memory.entries));
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* non-normal memory attribute */
	reset_stubs();
	mm.host_nr_vmas = 2;
	vmas[1].vm_page_prot = PTE_ATTRINDX(1);
	assert(do_register(&f, pagev, 2, 0x400000) == -EINVAL);
	assert(alloc_calls == 0);
	vmas[1].vm_page_prot = 0;

	/* start + total overflow */
	reset_stubs();
	assert(do_register(&f, pagev, 2, (unsigned long)-PAGE_SIZE) == -EINVAL);
	assert(alloc_calls == 0);

	hosttest_current.mm = NULL;
	fixture_free(&f);
}

static void test_register_pending_vm(void)
{
	struct fixture f;
	struct page pages[2];
	struct page *pagev[2] = { &pages[0], &pages[1] };
	struct mitee_vm_backing *backing;
	struct mitee_memory *mem;
	void *buf;
	unsigned long start;

	fixture_init(&f);
	buf = calloc(1, PAGE_SIZE);
	assert(buf);
	start = (unsigned long)buf;
	pages[0].refcount = 1;
	pages[1].refcount = 1;
	pages[0].paddr = 0x60000;
	pages[1].paddr = 0x61000;
	f.shm.offset = 0;
	f.shm.size = 2 * PAGE_SIZE;
	f.shm.flags = 0;
	f.shm.kaddr = (void *)start;

	backing = calloc(1, sizeof(*backing));
	assert(backing);
	backing->ctx = &f.ctx;
	backing->addr = buf;
	backing->size = f.shm.size;
	refcount_set(&backing->refs, 1);
	list_add_tail(&backing->pending, &f.tee->memory.pending_vm);

	reset_stubs();
	fake_virt_ok = 0;
	fake_vmalloc_ok = 1;
	assert(do_register(&f, pagev, 2, start) == 0);
	assert(backing->closing);
	assert(backing->refs.refs == 2);
	assert(list_empty(&f.tee->memory.pending_vm));
	mem = first_mem(&f);
	assert(mem->owned_vm == backing);
	assert(pages[0].refcount == 2 && pages[1].refcount == 2);
	unlink_and_free_mem(&f, mem);
	assert(list_empty(&f.tee->memory.entries));
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(backing->refs.refs == 1);
	mitee_vm_backing_put(backing);

	/* vmalloc start without a matching pending backing */
	reset_stubs();
	fake_virt_ok = 0;
	fake_vmalloc_ok = 1;
	assert(do_register(&f, pagev, 2, start) == -EINVAL);
	assert(alloc_calls == 4);
	assert(sg_free_calls == 1);
	assert(list_empty(&f.tee->memory.entries));
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(share_calls == 0 && hyp_calls == 0);

	/* mismatched backing remains pending */
	reset_stubs();
	backing = calloc(1, sizeof(*backing));
	backing->ctx = &f.ctx;
	backing->addr = (void *)start;
	backing->size = f.shm.size + 1;
	refcount_set(&backing->refs, 1);
	list_add_tail(&backing->pending, &f.tee->memory.pending_vm);
	assert(do_register(&f, pagev, 2, start) == -EINVAL);
	assert(!list_empty(&f.tee->memory.pending_vm));
	assert(!backing->closing && backing->refs.refs == 1);
	list_del(&backing->pending);
	free(backing);

	/* pending match + share failure cleans up owned_vm reference */
	buf = calloc(1, PAGE_SIZE);
	assert(buf);
	start = (unsigned long)buf;
	f.shm.kaddr = buf;
	backing = calloc(1, sizeof(*backing));
	backing->ctx = &f.ctx;
	backing->addr = buf;
	backing->size = f.shm.size;
	refcount_set(&backing->refs, 1);
	list_add_tail(&backing->pending, &f.tee->memory.pending_vm);
	reset_stubs();
	fake_virt_ok = 0;
	fake_vmalloc_ok = 1;
	share_ret = -EIO;
	assert(do_register(&f, pagev, 2, start) == -EIO);
	assert(backing->closing);
	assert(backing->refs.refs == 1);
	assert(list_empty(&f.tee->memory.pending_vm));
	assert(list_empty(&f.tee->memory.entries));
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(sg_free_calls == 1 && hyp_calls == 2);
	mitee_vm_backing_put(backing);

	fixture_free(&f);
}

static void test_register_cleanup_paths(void)
{
	struct fixture f;
	struct page pages[2];
	struct page *pagev[2] = { &pages[0], &pages[1] };
	struct mitee_memory *mem;
	unsigned long start = 0x10000;

	fixture_init(&f);
	pages[0].refcount = 1;
	pages[1].refcount = 1;
	pages[0].paddr = 0x10000;
	pages[1].paddr = 0x11000;
	f.shm.offset = 0;
	f.shm.size = 2 * PAGE_SIZE;
	f.shm.flags = 0;

	/* kzalloc(mem) failure */
	reset_stubs();
	fake_virt_ok = 1;
	alloc_fail_at = 1;
	assert(do_register(&f, pagev, 2, start) == -ENOMEM);
	assert(alloc_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(sg_free_calls == 0);

	/* kmemdup(pages) failure */
	reset_stubs();
	fake_virt_ok = 1;
	alloc_fail_at = 2;
	assert(do_register(&f, pagev, 2, start) == -ENOMEM);
	assert(alloc_calls == 2);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(sg_free_calls == 0);

	/* sg_alloc_table_from_pages_segment failure */
	reset_stubs();
	fake_virt_ok = 1;
	sg_alloc_fail_flag = 1;
	assert(do_register(&f, pagev, 2, start) == -ENOMEM);
	assert(alloc_calls == 2);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(sg_free_calls == 0);

	/* ghd_rm_get_vmid self failure */
	reset_stubs();
	fake_virt_ok = 1;
	vmid_fail_at = 1;
	assert(do_register(&f, pagev, 2, start) == -EIO);
	assert(vmid_calls == 1);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* ghd_rm_get_vmid peer failure */
	reset_stubs();
	fake_virt_ok = 1;
	vmid_fail_at = 2;
	assert(do_register(&f, pagev, 2, start) == -EIO);
	assert(vmid_calls == 2);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* ACL allocation failure (SGL still allocated then freed) */
	reset_stubs();
	fake_virt_ok = 1;
	alloc_fail_at = 3;
	assert(do_register(&f, pagev, 2, start) == -ENOMEM);
	assert(alloc_calls == 4);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* SGL allocation failure */
	reset_stubs();
	fake_virt_ok = 1;
	alloc_fail_at = 4;
	assert(do_register(&f, pagev, 2, start) == -ENOMEM);
	assert(alloc_calls == 4);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* registry closed while locked */
	reset_stubs();
	fake_virt_ok = 1;
	f.tee->memory.closed = true;
	assert(do_register(&f, pagev, 2, start) == -ESHUTDOWN);
	assert(alloc_calls == 4);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(list_empty(&f.tee->memory.entries));
	f.tee->memory.closed = false;

	/* hyp_assign_table failure (other than -99) */
	reset_stubs();
	fake_virt_ok = 1;
	hyp_fail_at = 1;
	hyp_ret = -EIO;
	assert(do_register(&f, pagev, 2, start) == -EIO);
	assert(hyp_calls == 1 && share_calls == 0);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(list_empty(&f.tee->memory.entries));

	/* hyp_assign_table -99 leaves an uncertain, retired entry */
	reset_stubs();
	fake_virt_ok = 1;
	hyp_fail_at = 1;
	hyp_ret = -99;
	assert(do_register(&f, pagev, 2, start) == -99);
	assert(hyp_calls == 1 && share_calls == 0);
	assert(sg_free_calls == 0);
	assert(!list_empty(&f.tee->memory.entries));
	mem = first_mem(&f);
	assert(mem->registered == 1 && mem->retired && mem->uncertain);
	assert(!mem->assigned && !mem->shared && !mem->notify);
	assert(mem->shm == NULL);
	assert(pages[0].refcount == 2 && pages[1].refcount == 2);
	unlink_and_free_mem(&f, mem);
	assert(list_empty(&f.tee->memory.entries));
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	/* ghd_rm_mem_share failure, reclaim succeeds -> full cleanup */
	reset_stubs();
	fake_virt_ok = 1;
	share_ret = -EIO;
	assert(do_register(&f, pagev, 2, start) == -EIO);
	assert(share_calls == 1);
	assert(hyp_calls == 2);
	assert(hyp_last_sn == 2);
	assert(hyp_last_src[0] == 7 && hyp_last_src[1] == 9);
	assert(hyp_last_dn == 1 && hyp_last_dv[0] == 7 && hyp_last_dp[0] == 7);
	assert(reclaim_calls == 0);
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);
	assert(list_empty(&f.tee->memory.entries));

	/* ghd_rm_mem_share failure, reclaim fails -> retained entry */
	reset_stubs();
	fake_virt_ok = 1;
	share_ret = -EIO;
	hyp_fail_at = 2;
	hyp_ret = -EIO;
	assert(do_register(&f, pagev, 2, start) == -EIO);
	assert(share_calls == 1);
	assert(hyp_calls == 2);
	assert(sg_free_calls == 0);
	assert(!list_empty(&f.tee->memory.entries));
	mem = first_mem(&f);
	assert(mem->registered == 1 && mem->retired);
	assert(mem->assigned);
	assert(!mem->shared && !mem->notify);
	assert(pages[0].refcount == 2 && pages[1].refcount == 2);
	unlink_and_free_mem(&f, mem);
	assert(list_empty(&f.tee->memory.entries));
	assert(sg_free_calls == 1);
	assert(pages[0].refcount == 1 && pages[1].refcount == 1);

	fixture_free(&f);
}

static void test_register_offset_boundaries(void)
{
	struct fixture f;
	struct page page;
	struct page *pagev[1] = { &page };
	struct mitee_memory *mem;
	unsigned long total = PAGE_SIZE;

	fixture_init(&f);
	page.refcount = 1;
	page.paddr = 0x30000;
	f.shm.flags = 0;
	f.shm.size = 1;

	/* offset 4095 with size 1 is accepted */
	f.shm.offset = 4095;
	reset_stubs();
	fake_virt_ok = 1;
	share_handle_out = 0x55aa55aa;
	assert(do_register(&f, pagev, 1, 0x30000) == 0);
	mem = first_mem(&f);
	assert(mem->count == 1 && page.refcount == 2);
	assert(mem->handle == 0x55aa55aa && f.shm.sec_world_id == 0x55aa55aa);
	assert(share_calls == 1);
	assert(last_acl_len == 12);
	assert(last_sgl_len == 6 + 16);
	assert(rd32(last_sgl + 0) == 1);
	assert(rd64(last_sgl + 6) == 0x30000);
	assert(rd64(last_sgl + 14) == PAGE_SIZE);
	unlink_and_free_mem(&f, mem);
	assert(page.refcount == 1);

	/* offset 4095 with size 2 is rejected (1 byte left) */
	f.shm.size = 2;
	reset_stubs();
	fake_virt_ok = 1;
	assert(do_register(&f, pagev, 1, 0x30000) == -EINVAL);
	assert(alloc_calls == 0);

	/* offset == PAGE_SIZE is rejected */
	f.shm.offset = PAGE_SIZE;
	f.shm.size = 0;
	reset_stubs();
	assert(do_register(&f, pagev, 1, 0x30000) == -EINVAL);
	assert(alloc_calls == 0);
	assert(page.refcount == 1);

	(void)total;
	fixture_free(&f);
}

int main(void)
{
	test_existing();
	test_register_validation();
	test_register_success_normal();
	test_register_user_range();
	test_register_pending_vm();
	test_register_cleanup_paths();
	test_register_offset_boundaries();
	printf("host memory tests: ALL PASS\n");
	return 0;
}
