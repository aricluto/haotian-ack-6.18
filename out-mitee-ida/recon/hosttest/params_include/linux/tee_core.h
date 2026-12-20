#ifndef _FAKE_TEE_CORE_H
#define _FAKE_TEE_CORE_H
#include <linux/cdev.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/mm.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/types.h>
#define TEE_SHM_DYNAMIC 1
#define TEE_SHM_USER_MAPPED 2
#define TEE_SHM_PRIV 8
#define TEE_SHM_POOL 4
#define TEE_IOC_SUPPL_RECV 0x8010A406UL
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT 3

struct tee_context;
struct tee_shm {
	struct tee_context *ctx;
	phys_addr_t paddr;
	void *kaddr;
	size_t size;
	unsigned int offset;
	struct page **pages;
	size_t num_pages;
	refcount_t refcount;
	u32 flags;
	int id;
	u64 sec_world_id;
};

struct tee_context {
	struct tee_device *teedev;
	void *data;
	bool cap_memref_null;
};

struct tee_device {
	void *drvdata;
	struct cdev cdev;
};

struct tee_param_memref {
	size_t shm_offs;
	size_t size;
	struct tee_shm *shm;
};

struct tee_param_value {
	u64 a;
	u64 b;
	u64 c;
};

struct tee_param {
	u64 attr;
	union {
		struct tee_param_memref memref;
		struct tee_param_value value;
	} u;
};

struct tee_desc;
struct tee_driver_ops;
struct tee_shm_pool;
struct tee_shm_pool_ops {
	int (*alloc)(struct tee_shm_pool *pool, struct tee_shm *shm, size_t size, size_t align);
	void (*free)(struct tee_shm_pool *pool, struct tee_shm *shm);
	void (*destroy_pool)(struct tee_shm_pool *pool);
};
struct tee_shm_pool { const struct tee_shm_pool_ops *ops; void *private_data; };

static inline struct tee_context *teedev_open(struct tee_device *d) { (void)d; return NULL; }
static inline void teedev_close_context(struct tee_context *c) { (void)c; }
static inline struct tee_shm *tee_shm_alloc_priv_buf(struct tee_context *c, size_t s) { (void)c; (void)s; return NULL; }
static inline struct tee_shm *tee_shm_alloc_kernel_buf(struct tee_context *c, size_t s) { (void)c; (void)s; return NULL; }

static inline int tee_shm_get_pa(struct tee_shm *s, size_t o, phys_addr_t *p)
{
	if (!s || o >= s->size)
		return -EINVAL;
	if (p)
		*p = s->paddr + o;
	return 0;
}

static inline void *tee_shm_get_va(struct tee_shm *s, size_t o)
{
	if (!s || !s->kaddr || o >= s->size)
		return ERR_PTR(-EINVAL);
	return (void *)((u8 *)s->kaddr + o);
}

static inline void *tee_get_drvdata(struct tee_device *d) { return d ? d->drvdata : NULL; }
static inline struct tee_shm *tee_shm_register_kernel_buf(struct tee_context *c, void *a, size_t l) { (void)c; (void)a; (void)l; return NULL; }
void hosttest_tee_shm_put(struct tee_shm *s) __attribute__((weak));
static inline void tee_shm_put(struct tee_shm *s)
{
	if (hosttest_tee_shm_put)
		hosttest_tee_shm_put(s);
}
static inline struct tee_shm_pool *tee_shm_pool_alloc_res_mem(unsigned long v, phys_addr_t p, size_t s, int o) { (void)v; (void)p; (void)s; (void)o; return calloc(1, sizeof(struct tee_shm_pool)); }
#endif
