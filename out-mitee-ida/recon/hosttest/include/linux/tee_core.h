#ifndef _FAKE_TEE_CORE_H
#define _FAKE_TEE_CORE_H
#include <linux/cdev.h>
#include <linux/types.h>
#include <linux/slab.h>
#include <linux/refcount.h>
#include <linux/uuid.h>
#include <linux/err.h>
#define TEE_SHM_PRIV 8
#define TEE_SHM_DYNAMIC 1
#define TEE_SHM_POOL 4
#define TEE_SHM_USER_MAPPED 2
#define TEE_IOC_SHM_ALLOC 0xC010A401UL
#define TEE_IOC_SUPPL_RECV 0xC010A406UL
#define TEE_IOCTL_UUID_LEN 16
#define TEE_DESC_PRIVILEGED 0x1
#define TEE_IOCTL_PARAM_ATTR_TYPE_MASK 0xff
#define TEE_IOCTL_PARAM_ATTR_META 0x100
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT 1
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT 2
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT 3
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT 5
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT 6
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT 7
struct tee_context;
struct page;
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
static inline bool tee_param_is_memref(struct tee_param *param)
{
	switch (param->attr & TEE_IOCTL_PARAM_ATTR_TYPE_MASK) {
	case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT:
	case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT:
	case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT:
		return true;
	default:
		return false;
	}
}
struct tee_ioctl_shm_alloc_data {
	u64 size;
	u32 flags;
	s32 id;
};
struct tee_ioctl_open_session_arg {
	u8 uuid[TEE_IOCTL_UUID_LEN];
	u8 clnt_uuid[TEE_IOCTL_UUID_LEN];
	u32 clnt_login;
	u32 cancel_id;
	u32 session;
	u32 ret;
	u32 ret_origin;
	u32 num_params;
};
struct tee_ioctl_invoke_arg {
	u32 func;
	u32 session;
	u32 cancel_id;
	u32 ret;
	u32 ret_origin;
	u32 num_params;
};
struct tee_ioctl_version_data {
	u32 impl_id;
	u32 impl_caps;
	u32 gen_caps;
};
struct module;
struct tee_desc;
struct tee_driver_ops {
	void (*get_version)(struct tee_device *teedev,
			    struct tee_ioctl_version_data *vers);
	int (*open)(struct tee_context *ctx);
	void (*close_context)(struct tee_context *ctx);
	void (*release)(struct tee_context *ctx);
	int (*open_session)(struct tee_context *ctx,
			    struct tee_ioctl_open_session_arg *arg,
			    struct tee_param *param);
	int (*close_session)(struct tee_context *ctx, u32 session);
	int (*system_session)(struct tee_context *ctx, u32 session);
	int (*invoke_func)(struct tee_context *ctx,
			   struct tee_ioctl_invoke_arg *arg,
			   struct tee_param *param);
	int (*object_invoke_func)(struct tee_context *ctx,
				  struct tee_ioctl_invoke_arg *arg,
				  struct tee_param *param);
	int (*cancel_req)(struct tee_context *ctx, u32 cancel_id, u32 session);
	int (*supp_recv)(struct tee_context *ctx, u32 *func, u32 *num_params,
			 struct tee_param *param);
	int (*supp_send)(struct tee_context *ctx, u32 ret, u32 num_params,
			 struct tee_param *param);
	int (*shm_register)(struct tee_context *ctx, struct tee_shm *shm,
			    struct page **pages, size_t num_pages,
			    unsigned long start);
	int (*shm_unregister)(struct tee_context *ctx, struct tee_shm *shm);
};
struct tee_desc {
	const char *name;
	const struct tee_driver_ops *ops;
	struct module *owner;
	u32 flags;
};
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
int hosttest_tee_shm_get_pa(struct tee_shm *s, size_t o, phys_addr_t *p)
	__attribute__((weak));
static inline int tee_shm_get_pa(struct tee_shm *s, size_t o, phys_addr_t *p)
{
	if (hosttest_tee_shm_get_pa)
		return hosttest_tee_shm_get_pa(s, o, p);
	if (!s || !p)
		return -1;
	*p = s->paddr + o;
	return 0;
}
void *hosttest_tee_shm_get_va(struct tee_shm *s, size_t o)
	__attribute__((weak));
static inline void *tee_shm_get_va(struct tee_shm *s, size_t o)
{
	if (hosttest_tee_shm_get_va)
		return hosttest_tee_shm_get_va(s, o);
	return s ? (void *)((char *)s->kaddr + o) : NULL;
}
int tee_shm_get_fd(struct tee_shm *s);
static inline void *tee_get_drvdata(struct tee_device *d) { return d ? d->drvdata : NULL; }
static inline struct tee_shm *tee_shm_register_kernel_buf(struct tee_context *c, void *a, size_t l) { (void)c; (void)a; (void)l; return NULL; }
int tee_session_calc_client_uuid(uuid_t *uuid, u32 connection_method,
				 const u8 connection_data[TEE_IOCTL_UUID_LEN]);
void hosttest_tee_shm_put(struct tee_shm *s) __attribute__((weak));
static inline void tee_shm_put(struct tee_shm *s)
{
	if (hosttest_tee_shm_put)
		hosttest_tee_shm_put(s);
}
struct tee_shm *hosttest_tee_shm_get_from_id(struct tee_context *ctx, int id)
	__attribute__((weak));
static inline struct tee_shm *tee_shm_get_from_id(struct tee_context *ctx, int id)
{
	if (hosttest_tee_shm_get_from_id)
		return hosttest_tee_shm_get_from_id(ctx, id);
	return ERR_PTR(-EINVAL);
}
static inline struct tee_shm_pool *tee_shm_pool_alloc_res_mem(unsigned long v, phys_addr_t p, size_t s, int o) { (void)v; (void)p; (void)s; (void)o; return calloc(1, sizeof(struct tee_shm_pool)); }
#endif
