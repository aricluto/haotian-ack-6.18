#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/cpumask.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/tee_core.h>
#include <linux/types.h>

#include "mitee_call.h"
#include "mitee_memory.h"
#include "mitee_msgq_owner.h"
#include "mitee_msgq_platform.h"
#include "mitee_probe.h"
#include "mitee_rpc.h"
#include "mitee_shm.h"
#include "mitee_smc_notify.h"
#include "mitee_supp.h"
#include "mitee_tasks.h"
#include "mitee_tee.h"
#include "mitee_yield.h"

int init_module(void);
extern const struct tee_desc mitee_client_desc;
extern const struct tee_desc mitee_supp_desc;

#define CHECK(cond)								\
	do {									\
		if (!(cond)) {							\
			fprintf(stderr, "FAIL %s:%d: %s\n",			\
				__func__, __LINE__, #cond);			\
			return 1;						\
		}								\
	} while (0)

enum ev_id {
	EV_PARSE = 1,
	EV_GET_PARENT,
	EV_FIND_PROP,
	EV_COUNT_BINDING,
	EV_READ_BINDING,
	EV_SUPP_INIT,
	EV_OWNER_INIT,
	EV_MEMORY_INIT,
	EV_RPC_INIT,
	EV_RPC_CB,
	EV_TASKS_INIT,
	EV_SHM_CREATE,
	EV_SET_TRACKER,
	EV_OWNER_OPEN,
	EV_TASKS_START,
	EV_TEE_ALLOC,
	EV_CLIENT_INIT,
	EV_SUPP_DEV_INIT,
	EV_TUI_CREATE,
	EV_TUI_UNREGS,
	EV_TEE_REGISTER,
	EV_TEE_UNREGISTER,
	EV_SMC_INIT,
	EV_DEV_LOG,
	EV_TASKS_STOP,
	EV_RPC_CLOSE,
	EV_MEMORY_CLOSE,
	EV_OWNER_CLOSE,
	EV_IDR_DESTROY,
	EV_POOL_DESTROY,
	EV_MEMUNMAP,
	EV_MEMORY_TRACK,
	EV_MEMORY_UNTRACK,
	EV_OWNER_CALL,
	EV_PLATFORM_REGISTER,
	EV_PLATFORM_UNREGISTER,
};

struct event {
	int id;
	long a;
	long b;
	long c;
};

#define MAX_EVENTS 256
static struct event events[MAX_EVENTS];
static int event_count;

static void record(int id, long a, long b, long c)
{
	if (event_count < MAX_EVENTS) {
		events[event_count].id = id;
		events[event_count].a = a;
		events[event_count].b = b;
		events[event_count].c = c;
	}
	event_count++;
}

static int count_events(int id)
{
	int i, count = 0;

	for (i = 0; i < event_count && i < MAX_EVENTS; i++)
		if (events[i].id == id)
			count++;
	return count;
}

static int find_event_from(int id, int start)
{
	int i;

	for (i = start; i < event_count && i < MAX_EVENTS; i++)
		if (events[i].id == id)
			return i;
	return -1;
}

static int assert_sequence(const int *seq, int count)
{
	int pos = 0;
	int i;

	for (i = 0; i < count; i++) {
		pos = find_event_from(seq[i], pos);
		if (pos < 0)
			return 0;
		pos++;
	}
	return 1;
}

struct test_node {
	struct device_node node;
	const char *compat;
	bool has_tui;
	bool has_binding;
	int binding_count;
	u32 binding[4];
	int read_fail_at;
};

struct mitee_tui_device {
	int dummy;
};

struct mock_state {
	int parse_ret;
	u64 cfg_base;
	u64 cfg_size;
	int owner_init_ret;
	int memory_init_ret;
	int rpc_init_ret;
	int rpc_cb_ret[2];
	int tasks_init_ret;
	int shm_create_ret;
	int owner_open_ret;
	int tasks_start_ret;
	int client_alloc_ret;
	int supp_alloc_ret;
	int client_dev_init_ret;
	int supp_dev_init_ret;
	int tui_create_ret;
	int client_reg_ret;
	int supp_reg_ret;
	int memory_close_ret;
	int owner_close_ret;
	int owner_call_ret;
	int platform_register_ret;
	void *mapping_out;

	struct device_node *parent;
	struct device_node *children[4];
	int child_count;
	int child_walk_calls;
	int find_prop_calls;
	struct device_node *find_prop_node;
	struct device_node *count_binding_node;
	struct device_node *match_node;
	struct device_node *parse_node;
	struct mitee_msgq_platform_config owner_open_cfg;

	struct mitee_tee *tee;
	struct mitee_supp *supp_addr;
	struct idr *supp_ids_arg;
	struct mitee_msgq_owner *owner_addr;
	struct mitee_shm_registry *memory_addr;
	struct mitee_rpc_dispatch *rpc_addr;
	struct mitee_tasks *tasks_addr;
	u64 shm_base;
	u64 shm_size;
	void **shm_mapping_ptr;
	struct tee_shm_pool *pool;

	int supp_init_calls;
	struct mitee_supp *supp_init_arg;
	int owner_init_calls;
	struct mitee_msgq_owner *owner_init_arg;
	int memory_init_calls;
	struct mitee_tee *memory_init_arg;
	int rpc_init_calls;
	struct mitee_rpc_dispatch *rpc_init_rpc;
	const struct mitee_rpc_buffer_ops *rpc_init_ops;
	void *rpc_init_data;
	int rpc_cb_calls;
	struct mitee_rpc_dispatch *rpc_cb_rpc[4];
	u32 rpc_cb_module[4];
	u32 rpc_cb_op[4];
	mitee_rpc_context_fn rpc_cb_fn[4];
	void *rpc_cb_data[4];
	int tasks_init_calls;
	struct mitee_tasks *tasks_init_tasks;
	struct mitee_msgq_owner *tasks_init_owner;
	const struct mitee_yield_ops *tasks_init_ops;
	void *tasks_init_data;
	int tasks_start_calls;
	u32 tasks_start_count;
	cpumask_t affinity_mask;
	bool affinity_seen;
	int tasks_stop_calls;
	struct mitee_tasks *tasks_stop_arg;
	int owner_open_calls;
	int set_tracker_calls;
	int (*tracker_track)(void *, struct tee_shm *);
	void (*tracker_untrack)(void *, struct tee_shm *);
	void *tracker_data;
	int memory_track_calls;
	int memory_untrack_calls;
	struct mitee_shm_registry *tracked_reg;
	struct tee_shm *tracked_shm;
	int client_init_calls;
	int supp_dev_init_calls;
	int tui_create_calls;
	void *tui_parent;
	struct mitee_msgq_owner *tui_owner;
	struct mitee_rpc_dispatch *tui_rpc;
	int tui_unreg_calls;
	struct mitee_tui_device *tui_unreg_arg;
	int tee_alloc_calls;
	const struct tee_desc *tee_alloc_desc[4];
	int tee_alloc_dev_null[4];
	struct tee_shm_pool *tee_alloc_pool[4];
	void *tee_alloc_data[4];
	int tee_register_calls;
	struct tee_device *tee_reg_dev[4];
	bool tee_reg_published[4];
	int tee_unregister_calls;
	struct tee_device *tee_unreg_dev[8];
	bool tee_unreg_published[8];
	int smc_init_calls;
	mitee_call_fn smc_fn;
	int log_info_calls;
	int log_err_calls;
	char log_info_msg[256];
	char log_err_msg[256];
	struct device *log_dev;
	int rpc_close_calls;
	struct mitee_rpc_dispatch *rpc_close_arg;
	int memory_close_calls;
	struct mitee_shm_registry *memory_close_arg;
	int owner_close_calls;
	struct mitee_msgq_owner *owner_close_arg;
	int idr_destroy_calls;
	struct idr *idr_destroy_arg;
	int pool_destroy_calls;
	struct tee_shm_pool *pool_destroy_arg;
	int memunmap_calls;
	void *memunmap_arg;
	int owner_call_calls;
	struct mitee_msgq_owner *owner_call_owner;
	union mitee_call_args *owner_call_args;
	union mitee_call_args owner_call_copy;
	int platform_register_calls;
	struct platform_driver *driver;
	int platform_unregister_calls;
	struct platform_driver *unregistered_driver;
	int alloc_fail_calls;
	int alloc_fail_once;
};

static struct mock_state mock;
static struct test_node nodes[4];
static struct device_node root_node;
static struct device_node pdev_node;
static struct platform_device pdev;
static struct property tui_prop;
static struct tee_shm_pool mock_pool;
static struct tee_device mock_client_dev;
static struct tee_device mock_supp_dev;
static struct mitee_tui_device mock_tui_dev;

static int mock_pool_alloc(struct tee_shm_pool *pool, struct tee_shm *shm,
			   size_t size, size_t align)
{
	(void)pool;
	(void)shm;
	(void)size;
	(void)align;
	return 0;
}

static void mock_pool_free(struct tee_shm_pool *pool, struct tee_shm *shm)
{
	(void)pool;
	(void)shm;
}

static void host_pool_destroy(struct tee_shm_pool *pool)
{
	mock.pool_destroy_calls++;
	mock.pool_destroy_arg = pool;
	record(EV_POOL_DESTROY, (long)pool, 0, 0);
}

static const struct tee_shm_pool_ops host_pool_ops = {
	.alloc = mock_pool_alloc,
	.free = mock_pool_free,
	.destroy_pool = host_pool_destroy,
};

static void reset_events(void)
{
	memset(events, 0, sizeof(events));
	event_count = 0;
}

static void reset_all(void)
{
	memset(&mock, 0, sizeof(mock));
	memset(nodes, 0, sizeof(nodes));
	{
		int i;

		for (i = 0; i < 4; i++)
			nodes[i].read_fail_at = -1;
	}
	memset(&mock_pool, 0, sizeof(mock_pool));
	memset(&mock_client_dev, 0, sizeof(mock_client_dev));
	memset(&mock_supp_dev, 0, sizeof(mock_supp_dev));
	memset(&mock_tui_dev, 0, sizeof(mock_tui_dev));
	memset(&pdev, 0, sizeof(pdev));
	reset_events();
	mock.mapping_out = (void *)(uintptr_t)0x1234;
	mock_pool.ops = &host_pool_ops;
	nr_cpu_ids = 8;
	__cpu_possible_mask.bits[0] = 0x3f;
}

static void setup_basic(void)
{
	reset_all();
	nodes[0].compat = "xiaomi,mitee";
	mock.match_node = &nodes[0].node;
	mock.parent = &root_node;
	mock.children[0] = &nodes[0].node;
	mock.child_count = 1;
	mock.cfg_base = 0x80000000ULL;
	mock.cfg_size = 0x200000ULL;
	pdev.dev.of_node = &pdev_node;
	pdev.dev.refcount = 1;
	pdev.dev.driver_data = NULL;
}

static struct test_node *node_desc(const struct device_node *node)
{
	int i;

	for (i = 0; i < 4; i++)
		if (node == &nodes[i].node)
			return &nodes[i];
	return NULL;
}

int hosttest_alloc_fail(void)
{
	if (!mock.alloc_fail_once)
		return 0;
	mock.alloc_fail_once = 0;
	mock.alloc_fail_calls++;
	return 1;
}

int hosttest_dev_log(int level, struct device *dev, const char *fmt, ...)
{
	va_list ap;
	char *dst = level ? mock.log_err_msg : mock.log_info_msg;

	mock.log_dev = dev;
	if (level)
		mock.log_err_calls++;
	else
		mock.log_info_calls++;
	va_start(ap, fmt);
	vsnprintf(dst, 256, fmt, ap);
	va_end(ap);
	record(EV_DEV_LOG, level, (long)dev, (long)dst);
	return 0;
}

unsigned int nr_cpu_ids;
struct cpumask __cpu_possible_mask;

struct device_node *of_get_parent(const struct device_node *node)
{
	record(EV_GET_PARENT, (long)node, 0, 0);
	return mock.parent;
}

struct device_node *of_get_next_available_child(const struct device_node *parent,
						struct device_node *prev)
{
	int i;

	(void)parent;
	mock.child_walk_calls++;
	if (!prev)
		return mock.child_count ? mock.children[0] : NULL;
	for (i = 0; i < mock.child_count; i++) {
		if (mock.children[i] == prev)
			return i + 1 < mock.child_count ?
			       mock.children[i + 1] : NULL;
	}
	return NULL;
}

int of_device_is_compatible(const struct device_node *device,
			    const char *compat)
{
	struct test_node *tn = node_desc(device);

	if (!tn || !tn->compat)
		return 0;
	return strcmp(tn->compat, compat) == 0;
}

struct property *of_find_property(const struct device_node *np,
				  const char *name, int *lenp)
{
	struct test_node *tn;

	(void)lenp;
	mock.find_prop_calls++;
	mock.find_prop_node = (struct device_node *)np;
	record(EV_FIND_PROP, (long)np, (long)name, 0);
	if (!strcmp(name, "tui-supported")) {
		tn = node_desc(np);
		if (tn && tn->has_tui)
			return &tui_prop;
	}
	return NULL;
}

int of_property_count_elems_of_size(const struct device_node *np,
				    const char *propname, int elem_size)
{
	struct test_node *tn = node_desc(np);

	mock.count_binding_node = (struct device_node *)np;
	record(EV_COUNT_BINDING, (long)np, (long)propname, elem_size);
	if (!tn || !tn->has_binding)
		return -EINVAL;
	if (strcmp(propname, "binding-core") || elem_size != 4)
		return -EINVAL;
	return tn->binding_count;
}

int of_property_read_u32_index(const struct device_node *np,
			       const char *propname, u32 index,
			       u32 *out_value)
{
	struct test_node *tn = node_desc(np);

	if (!tn || !tn->has_binding || strcmp(propname, "binding-core"))
		return -EINVAL;
	if ((int)index == tn->read_fail_at)
		return -EIO;
	if (index >= (u32)tn->binding_count)
		return -EINVAL;
	*out_value = tn->binding[index];
	record(EV_READ_BINDING, index, tn->binding[index], 0);
	return 0;
}

int mitee_msgq_platform_parse(struct device_node *np,
			      struct mitee_msgq_platform_config *cfg)
{
	mock.parse_node = np;
	record(EV_PARSE, (long)np, (long)cfg, 0);
	if (mock.parse_ret)
		return mock.parse_ret;
	if (!cfg)
		return -EINVAL;
	cfg->base = mock.cfg_base;
	cfg->size = mock.cfg_size;
	cfg->label = 7;
	cfg->peer_name = GH_TRUSTED_VM;
	return 0;
}

void mitee_supp_init(struct mitee_supp *supp)
{
	mock.supp_init_calls++;
	mock.supp_init_arg = supp;
	mock.supp_addr = supp;
	mock.supp_ids_arg = &supp->ids;
	record(EV_SUPP_INIT, (long)supp, 0, 0);
}

int mitee_msgq_owner_init(struct mitee_msgq_owner *owner)
{
	mock.owner_init_calls++;
	mock.owner_init_arg = owner;
	mock.owner_addr = owner;
	record(EV_OWNER_INIT, (long)owner, 0, 0);
	return mock.owner_init_ret;
}

int mitee_msgq_owner_open(struct mitee_msgq_owner *owner,
			  const struct mitee_msgq_platform_config *cfg)
{
	mock.owner_open_calls++;
	if (cfg)
		mock.owner_open_cfg = *cfg;
	record(EV_OWNER_OPEN, (long)owner, (long)cfg, 0);
	return mock.owner_open_ret;
}

int mitee_msgq_owner_close(struct mitee_msgq_owner *owner)
{
	mock.owner_close_calls++;
	mock.owner_close_arg = owner;
	record(EV_OWNER_CLOSE, (long)owner, 0, 0);
	return mock.owner_close_ret;
}

int mitee_msgq_owner_call(struct mitee_msgq_owner *owner,
			  union mitee_call_args *args)
{
	mock.owner_call_calls++;
	mock.owner_call_owner = owner;
	mock.owner_call_args = args;
	if (args)
		mock.owner_call_copy = *args;
	record(EV_OWNER_CALL, (long)owner, (long)args, 0);
	return mock.owner_call_ret;
}

int mitee_memory_init(struct mitee_tee *tee)
{
	mock.memory_init_calls++;
	mock.memory_init_arg = tee;
	mock.tee = tee;
	mock.memory_addr = &tee->memory;
	record(EV_MEMORY_INIT, (long)tee, 0, 0);
	return mock.memory_init_ret;
}

int mitee_memory_close(struct mitee_shm_registry *reg)
{
	mock.memory_close_calls++;
	mock.memory_close_arg = reg;
	record(EV_MEMORY_CLOSE, (long)reg, 0, 0);
	return mock.memory_close_ret;
}

int mitee_memory_track(void *data, struct tee_shm *shm)
{
	struct mitee_shm_registry *reg = data;
	mock.memory_track_calls++;
	mock.tracked_reg = reg;
	mock.tracked_shm = shm;
	record(EV_MEMORY_TRACK, (long)reg, (long)shm, 0);
	return 0;
}

void mitee_memory_untrack(void *data, struct tee_shm *shm)
{
	struct mitee_shm_registry *reg = data;
	mock.memory_untrack_calls++;
	mock.tracked_reg = reg;
	mock.tracked_shm = shm;
	record(EV_MEMORY_UNTRACK, (long)reg, (long)shm, 0);
}

int mitee_rpc_dispatch_init(struct mitee_rpc_dispatch *rpc,
			    const struct mitee_rpc_buffer_ops *ops, void *data)
{
	mock.rpc_init_calls++;
	mock.rpc_init_rpc = rpc;
	mock.rpc_init_ops = ops;
	mock.rpc_init_data = data;
	mock.rpc_addr = rpc;
	record(EV_RPC_INIT, (long)rpc, (long)ops, (long)data);
	return mock.rpc_init_ret;
}

void mitee_rpc_dispatch_close(struct mitee_rpc_dispatch *rpc)
{
	mock.rpc_close_calls++;
	mock.rpc_close_arg = rpc;
	record(EV_RPC_CLOSE, (long)rpc, 0, 0);
}

int mitee_rpc_callback_register_context(struct mitee_rpc_dispatch *rpc,
					u32 module, u32 op,
					mitee_rpc_context_fn callback,
					void *data)
{
	int call = mock.rpc_cb_calls;

	if (call < 4) {
		mock.rpc_cb_rpc[call] = rpc;
		mock.rpc_cb_module[call] = module;
		mock.rpc_cb_op[call] = op;
		mock.rpc_cb_fn[call] = callback;
		mock.rpc_cb_data[call] = data;
	}
	mock.rpc_cb_calls++;
	record(EV_RPC_CB, (long)rpc, (long)module, (long)op);
	if (call < 2)
		return mock.rpc_cb_ret[call];
	return 0;
}

int mitee_tasks_init(struct mitee_tasks *tasks, struct mitee_msgq_owner *owner,
		     const struct mitee_yield_ops *ops, void *data)
{
	mock.tasks_init_calls++;
	mock.tasks_init_tasks = tasks;
	mock.tasks_init_owner = owner;
	mock.tasks_init_ops = ops;
	mock.tasks_init_data = data;
	mock.tasks_addr = tasks;
	record(EV_TASKS_INIT, (long)tasks, (long)owner, (long)ops);
	return mock.tasks_init_ret;
}

int mitee_tasks_start_affinity(struct mitee_tasks *tasks, u32 count,
			       void *affinity)
{
	mock.tasks_start_calls++;
	mock.tasks_start_count = count;
	if (affinity) {
		mock.affinity_mask = *(const cpumask_t *)affinity;
		mock.affinity_seen = true;
	}
	record(EV_TASKS_START, (long)tasks, count, (long)affinity);
	return mock.tasks_start_ret;
}

int mitee_tasks_stop(struct mitee_tasks *tasks)
{
	mock.tasks_stop_calls++;
	mock.tasks_stop_arg = tasks;
	record(EV_TASKS_STOP, (long)tasks, 0, 0);
	return 0;
}

struct tee_shm_pool *mitee_shm_pool_create(u64 base, u64 size, void **mapping)
{
	mock.shm_base = base;
	mock.shm_size = size;
	mock.shm_mapping_ptr = mapping;
	record(EV_SHM_CREATE, (long)base, (long)size, (long)mapping);
	if (mock.shm_create_ret)
		return ERR_PTR(mock.shm_create_ret);
	if (mapping)
		*mapping = mock.mapping_out;
	return &mock_pool;
}

void mitee_shm_pool_set_tracker(struct tee_shm_pool *pool,
				int (*track)(void *data, struct tee_shm *shm),
				void (*untrack)(void *data, struct tee_shm *shm),
				void *data)
{
	mock.set_tracker_calls++;
	mock.pool = pool;
	mock.tracker_track = track;
	mock.tracker_untrack = untrack;
	mock.tracker_data = data;
	record(EV_SET_TRACKER, (long)pool, (long)track, (long)data);
}

struct tee_device *tee_device_alloc(const struct tee_desc *teedesc,
				    struct device *dev,
				    struct tee_shm_pool *pool,
				    void *driver_data)
{
	int call = mock.tee_alloc_calls;
	struct tee_device *td;
	int err;

	if (call < 4) {
		mock.tee_alloc_desc[call] = teedesc;
		mock.tee_alloc_dev_null[call] = dev == NULL;
		mock.tee_alloc_pool[call] = pool;
		mock.tee_alloc_data[call] = driver_data;
	}
	mock.tee_alloc_calls++;
	record(EV_TEE_ALLOC, (long)teedesc, (long)pool,
	       (long)driver_data);
	if (teedesc == &mitee_client_desc) {
		td = &mock_client_dev;
		err = mock.client_alloc_ret;
	} else if (teedesc == &mitee_supp_desc) {
		td = &mock_supp_dev;
		err = mock.supp_alloc_ret;
	} else {
		return ERR_PTR(-EINVAL);
	}
	if (err)
		return ERR_PTR(err);
	memset(td, 0, sizeof(*td));
	td->drvdata = driver_data;
	return td;
}

int tee_device_register(struct tee_device *teedev)
{
	struct mitee_tee *tee = teedev ? teedev->drvdata : NULL;
	int call = mock.tee_register_calls;
	bool pub = tee ? tee->published : false;
	int ret = 0;

	if (call < 4) {
		mock.tee_reg_dev[call] = teedev;
		mock.tee_reg_published[call] = pub;
	}
	mock.tee_register_calls++;
	record(EV_TEE_REGISTER, (long)teedev, pub, 0);
	if (teedev == &mock_client_dev)
		ret = mock.client_reg_ret;
	else if (teedev == &mock_supp_dev)
		ret = mock.supp_reg_ret;
	return ret;
}

void tee_device_unregister(struct tee_device *teedev)
{
	struct mitee_tee *tee = teedev ? teedev->drvdata : NULL;
	int call = mock.tee_unregister_calls;
	bool pub = tee ? tee->published : false;

	if (call < 8) {
		mock.tee_unreg_dev[call] = teedev;
		mock.tee_unreg_published[call] = pub;
	}
	mock.tee_unregister_calls++;
	record(EV_TEE_UNREGISTER, (long)teedev, pub, 0);
}

int mitee_client_device_init(struct mitee_tee *tee)
{
	mock.client_init_calls++;
	record(EV_CLIENT_INIT, (long)tee, 0, 0);
	if (!mock.client_dev_init_ret)
		tee->client_fops = (void *)(uintptr_t)0x1111;
	return mock.client_dev_init_ret;
}

int mitee_supp_device_init(struct mitee_tee *tee)
{
	mock.supp_dev_init_calls++;
	record(EV_SUPP_DEV_INIT, (long)tee, 0, 0);
	if (!mock.supp_dev_init_ret)
		tee->supp.core_fops = (void *)(uintptr_t)0x2222;
	return mock.supp_dev_init_ret;
}

struct mitee_tui_device *mitee_tui_device_create(void *parent,
						 struct mitee_msgq_owner *owner,
						 struct mitee_rpc_dispatch *rpc)
{
	mock.tui_create_calls++;
	mock.tui_parent = parent;
	mock.tui_owner = owner;
	mock.tui_rpc = rpc;
	record(EV_TUI_CREATE, (long)parent, (long)owner, (long)rpc);
	if (mock.tui_create_ret)
		return ERR_PTR(mock.tui_create_ret);
	return &mock_tui_dev;
}

void mitee_tui_device_unregister(struct mitee_tui_device *device)
{
	mock.tui_unreg_calls++;
	mock.tui_unreg_arg = device;
	record(EV_TUI_UNREGS, (long)device, 0, 0);
}

void mitee_smc_notify_init(mitee_call_fn fn)
{
	mock.smc_init_calls++;
	mock.smc_fn = fn;
	record(EV_SMC_INIT, (long)fn, 0, 0);
}

u32 mitee_secure_memory_callback(void *data,
				 struct optee_msg_param_value *value,
				 void *buffer, u32 size, void *out)
{
	(void)data;
	(void)value;
	(void)buffer;
	(void)size;
	(void)out;
	return 0;
}

const struct tee_desc mitee_client_desc = {
	.name = "mitee-clnt",
};
const struct tee_desc mitee_supp_desc = {
	.name = "mitee-supp",
};
const struct mitee_rpc_buffer_ops mitee_tee_buffer_ops = {
	.map = NULL,
	.release = NULL,
};
const struct mitee_yield_ops mitee_tee_yield_ops = {
	.call = NULL,
	.cancel_rpc = NULL,
};

void idr_destroy(struct idr *idr);

void idr_init(struct idr *idr)
{
	(void)idr;
}

void idr_destroy(struct idr *idr)
{
	mock.idr_destroy_calls++;
	mock.idr_destroy_arg = idr;
	record(EV_IDR_DESTROY, (long)idr, 0, 0);
}

void *memremap(phys_addr_t addr, size_t size, int flags)
{
	(void)addr;
	(void)size;
	(void)flags;
	return NULL;
}

void memunmap(void *addr)
{
	mock.memunmap_calls++;
	mock.memunmap_arg = addr;
	record(EV_MEMUNMAP, (long)addr, 0, 0);
}

int __platform_driver_register(struct platform_driver *drv,
			       struct module *owner)
{
	(void)owner;
	mock.platform_register_calls++;
	mock.driver = drv;
	record(EV_PLATFORM_REGISTER, (long)drv, 0, 0);
	return mock.platform_register_ret;
}

void platform_driver_unregister(struct platform_driver *drv)
{
	mock.platform_unregister_calls++;
	mock.unregistered_driver = drv;
	record(EV_PLATFORM_UNREGISTER, (long)drv, 0, 0);
}

static int check_success_common(void)
{
	struct mitee_tee *tee = mock.tee;

	CHECK(tee != NULL);
	CHECK(tee->dev == &pdev.dev);
	CHECK(tee->owner_initialized);
	CHECK(tee->tasks_initialized);
	CHECK(tee->rpc_initialized);
	CHECK(tee->memory_initialized);
	CHECK(tee->published);
	CHECK(tee->shm_pool == &mock_pool);
	CHECK(tee->client == &mock_client_dev);
	CHECK(tee->supplicant == &mock_supp_dev);
	CHECK(tee->mapping == mock.mapping_out);
	CHECK(tee->client_fops == (void *)(uintptr_t)0x1111);
	CHECK(tee->supp.core_fops == (void *)(uintptr_t)0x2222);
	CHECK(pdev.dev.driver_data == tee);
	CHECK(pdev.dev.refcount == 2);
	CHECK(mock.parse_node == &pdev_node);
	CHECK(mock.find_prop_node == mock.match_node);
	CHECK(mock.count_binding_node == mock.match_node);
	CHECK(mock.supp_init_arg == &tee->supp);
	CHECK(mock.owner_init_arg == &tee->owner);
	CHECK(mock.memory_init_arg == tee);
	CHECK(mock.rpc_init_rpc == &tee->rpc);
	CHECK(mock.rpc_init_ops == &mitee_tee_buffer_ops);
	CHECK(mock.rpc_init_data == tee);
	CHECK(mock.rpc_cb_calls == 2);
	CHECK(mock.rpc_cb_op[0] == 0);
	CHECK(mock.rpc_cb_op[1] == 1);
	CHECK(mock.rpc_cb_module[0] == 0);
	CHECK(mock.rpc_cb_module[1] == 0);
	CHECK(mock.rpc_cb_fn[0] == mitee_secure_memory_callback);
	CHECK(mock.rpc_cb_fn[1] == mitee_secure_memory_callback);
	CHECK(mock.rpc_cb_data[0] == tee);
	CHECK(mock.rpc_cb_data[1] == tee);
	CHECK(mock.rpc_cb_rpc[0] == &tee->rpc);
	CHECK(mock.rpc_cb_rpc[1] == &tee->rpc);
	CHECK(mock.tasks_init_tasks == &tee->tasks);
	CHECK(mock.tasks_init_owner == &tee->owner);
	CHECK(mock.tasks_init_ops == &mitee_tee_yield_ops);
	CHECK(mock.tasks_init_data == tee);
	CHECK(mock.shm_base == mock.cfg_base);
	CHECK(mock.shm_size == mock.cfg_size);
	CHECK(mock.shm_mapping_ptr == &tee->mapping);
	CHECK(mock.pool == &mock_pool);
	CHECK(mock.tracker_data == &tee->memory);
	CHECK(mock.tracker_track != NULL);
	CHECK(mock.tracker_untrack != NULL);
	CHECK(mock.owner_open_calls == 1);
	CHECK(mock.owner_open_cfg.base == mock.cfg_base);
	CHECK(mock.owner_open_cfg.size == mock.cfg_size);
	CHECK(mock.owner_open_cfg.label == 7);
	CHECK(mock.owner_open_cfg.peer_name == GH_TRUSTED_VM);
	CHECK(mock.tasks_start_calls == 1);
	CHECK(mock.tasks_start_count == 1);
	CHECK(mock.tee_alloc_calls == 2);
	CHECK(mock.tee_alloc_desc[0] == &mitee_client_desc);
	CHECK(mock.tee_alloc_desc[1] == &mitee_supp_desc);
	CHECK(mock.tee_alloc_dev_null[0] && mock.tee_alloc_dev_null[1]);
	CHECK(mock.tee_alloc_pool[0] == &mock_pool);
	CHECK(mock.tee_alloc_pool[1] == &mock_pool);
	CHECK(mock.tee_alloc_data[0] == tee);
	CHECK(mock.tee_alloc_data[1] == tee);
	CHECK(mock.client_init_calls == 1);
	CHECK(mock.supp_dev_init_calls == 1);
	CHECK(mock.tee_register_calls == 2);
	CHECK(mock.tee_reg_dev[0] == &mock_client_dev);
	CHECK(mock.tee_reg_dev[1] == &mock_supp_dev);
	CHECK(mock.tee_reg_published[0]);
	CHECK(mock.tee_reg_published[1]);
	CHECK(mock.smc_init_calls == 1);
	CHECK(mock.smc_fn == mitee_notify_call);
	CHECK(mock.log_info_calls == 1);
	CHECK(mock.log_err_calls == 0);
	CHECK(mock.log_dev == &pdev.dev);
	CHECK(strcmp(mock.log_info_msg,
		     "MiTEE TEE/TUI backend published; VM readiness is asynchronous\n") == 0);
	CHECK(mock.tasks_stop_calls == 0);
	CHECK(mock.rpc_close_calls == 0);
	CHECK(mock.memory_close_calls == 0);
	CHECK(mock.owner_close_calls == 0);
	CHECK(mock.idr_destroy_calls == 0);
	CHECK(mock.pool_destroy_calls == 0);
	CHECK(mock.memunmap_calls == 0);
	CHECK(mock.tee_unregister_calls == 0);
	return 0;
}

static int check_full_cleanup(void)
{
	CHECK(mock.tasks_stop_calls == 1);
	CHECK(mock.tasks_stop_arg == mock.tasks_addr);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(!mock.tee_unreg_published[0]);
	CHECK(!mock.tee_unreg_published[1]);
	CHECK(mock.rpc_close_calls == 1);
	CHECK(mock.rpc_close_arg == mock.rpc_addr);
	CHECK(mock.memory_close_calls == 1);
	CHECK(mock.memory_close_arg == mock.memory_addr);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.owner_close_arg == mock.owner_addr);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.idr_destroy_arg == mock.supp_ids_arg);
	CHECK(mock.pool_destroy_calls == 1);
	CHECK(mock.pool_destroy_arg == &mock_pool);
	CHECK(mock.memunmap_calls == 1);
	CHECK(mock.memunmap_arg == mock.mapping_out);
	CHECK(pdev.dev.refcount == 1);
	CHECK(pdev.dev.driver_data == NULL);
	CHECK(mock.smc_init_calls == 0);
	CHECK(mock.log_err_calls == 0);
	return 0;
}

static int test_parse_fail(void)
{
	setup_basic();
	mock.parse_ret = -EIO;
	CHECK(mitee_probe(&pdev) == -EIO);
	CHECK(count_events(EV_PARSE) == 1);
	CHECK(count_events(EV_GET_PARENT) == 0);
	CHECK(mock.supp_init_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_parent_missing(void)
{
	setup_basic();
	mock.parent = NULL;
	CHECK(mitee_probe(&pdev) == -EINVAL);
	CHECK(count_events(EV_GET_PARENT) == 1);
	CHECK(mock.child_walk_calls == 0);
	CHECK(mock.find_prop_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_no_child(void)
{
	setup_basic();
	mock.child_count = 0;
	CHECK(mitee_probe(&pdev) == -ENODEV);
	CHECK(mock.child_walk_calls == 1);
	CHECK(mock.find_prop_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_duplicate_child(void)
{
	setup_basic();
	nodes[1].compat = "xiaomi,mitee";
	mock.children[1] = &nodes[1].node;
	mock.child_count = 2;
	CHECK(mitee_probe(&pdev) == -EINVAL);
	CHECK(mock.child_walk_calls >= 2);
	CHECK(mock.find_prop_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_nonmatch_siblings(void)
{
	setup_basic();
	nodes[0].compat = "foo,bar";
	nodes[1].compat = "xiaomi,mitee";
	nodes[2].compat = "baz,qux";
	mock.match_node = &nodes[1].node;
	mock.children[0] = &nodes[0].node;
	mock.children[1] = &nodes[1].node;
	mock.children[2] = &nodes[2].node;
	mock.child_count = 3;
	CHECK(mitee_probe(&pdev) == 0);
	CHECK(check_success_common() == 0);
	CHECK(mock.parse_node == &pdev_node);
	return 0;
}

static int test_binding_absent_possible_mask(void)
{
	setup_basic();
	__cpu_possible_mask.bits[0] = 0x2a;
	nodes[0].has_binding = false;
	CHECK(mitee_probe(&pdev) == 0);
	CHECK(mock.affinity_seen);
	CHECK(mock.affinity_mask.bits[0] == 0x2a);
	CHECK(check_success_common() == 0);
	return 0;
}

static int test_binding_explicit(void)
{
	setup_basic();
	__cpu_possible_mask.bits[0] = 0xf;
	nodes[0].has_binding = true;
	nodes[0].binding_count = 3;
	nodes[0].binding[0] = 0;
	nodes[0].binding[1] = 2;
	nodes[0].binding[2] = 3;
	CHECK(mitee_probe(&pdev) == 0);
	CHECK(mock.affinity_seen);
	CHECK(mock.affinity_mask.bits[0] == 0x0d);
	CHECK(count_events(EV_READ_BINDING) == 3);
	CHECK(check_success_common() == 0);
	return 0;
}

static int test_binding_invalid(void)
{
	int i;

	for (i = 0; i < 5; i++) {
		setup_basic();
		nodes[0].has_binding = true;
		if (i == 0) {
			nodes[0].binding_count = 0;
		} else if (i == 1) {
			nodes[0].binding_count = 9;
		} else if (i == 2) {
			nodes[0].binding_count = 2;
			nodes[0].binding[0] = 1;
			nodes[0].binding[1] = 8;
		} else if (i == 3) {
			nodes[0].binding_count = 2;
			nodes[0].binding[0] = 1;
			nodes[0].binding[1] = 7;
		} else {
			nodes[0].binding_count = 1;
			nodes[0].binding[0] = 1;
			nodes[0].read_fail_at = 0;
		}
		CHECK(mitee_probe(&pdev) == -EINVAL);
		CHECK(mock.supp_init_calls == 0);
		CHECK(mock.child_walk_calls >= 1);
		CHECK(pdev.dev.refcount == 1);
		CHECK(pdev.dev.driver_data == NULL);
	}
	return 0;
}

static int test_alloc_fail_then_retry(void)
{
	setup_basic();
	mock.alloc_fail_once = 1;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.alloc_fail_calls == 1);
	CHECK(mock.supp_init_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	CHECK(pdev.dev.driver_data == NULL);
	CHECK(mitee_probe(&pdev) == 0);
	CHECK(check_success_common() == 0);
	return 0;
}

static int test_owner_init_fail(void)
{
	setup_basic();
	mock.owner_init_ret = -EIO;
	CHECK(mitee_probe(&pdev) == -EIO);
	CHECK(mock.supp_init_calls == 1);
	CHECK(mock.owner_init_calls == 1);
	CHECK(mock.memory_init_calls == 0);
	CHECK(mock.tasks_stop_calls == 0);
	CHECK(mock.rpc_close_calls == 0);
	CHECK(mock.memory_close_calls == 0);
	CHECK(mock.owner_close_calls == 0);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.tee_unreg_dev[0] == NULL);
	CHECK(mock.tee_unreg_dev[1] == NULL);
	CHECK(!mock.tee_unreg_published[0]);
	CHECK(!mock.tee_unreg_published[1]);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.idr_destroy_arg == mock.supp_ids_arg);
	CHECK(mock.pool_destroy_calls == 0);
	CHECK(mock.memunmap_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	CHECK(pdev.dev.driver_data == NULL);
	return 0;
}

static int test_memory_init_fail(void)
{
	setup_basic();
	mock.memory_init_ret = -ENOMEM;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.memory_init_calls == 1);
	CHECK(mock.rpc_init_calls == 0);
	CHECK(mock.tasks_stop_calls == 0);
	CHECK(mock.rpc_close_calls == 0);
	CHECK(mock.memory_close_calls == 0);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.owner_close_arg == mock.owner_addr);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.idr_destroy_arg == mock.supp_ids_arg);
	CHECK(mock.pool_destroy_calls == 0);
	CHECK(mock.memunmap_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_rpc_init_fail(void)
{
	setup_basic();
	mock.rpc_init_ret = -EINVAL;
	CHECK(mitee_probe(&pdev) == -EINVAL);
	CHECK(mock.rpc_init_calls == 1);
	CHECK(mock.rpc_cb_calls == 0);
	CHECK(mock.rpc_close_calls == 0);
	CHECK(mock.memory_close_calls == 1);
	CHECK(mock.memory_close_arg == mock.memory_addr);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.owner_close_arg == mock.owner_addr);
	CHECK(mock.tasks_init_calls == 0);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.idr_destroy_arg == mock.supp_ids_arg);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_rpc_callback_fail(void)
{
	setup_basic();
	mock.rpc_cb_ret[0] = -ENOMEM;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.rpc_cb_calls == 1);
	CHECK(mock.rpc_close_calls == 1);
	CHECK(mock.memory_close_calls == 1);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.tasks_init_calls == 0);
	CHECK(pdev.dev.refcount == 1);

	setup_basic();
	mock.rpc_cb_ret[1] = -EINVAL;
	CHECK(mitee_probe(&pdev) == -EINVAL);
	CHECK(mock.rpc_cb_calls == 2);
	CHECK(mock.rpc_cb_op[0] == 0);
	CHECK(mock.rpc_cb_op[1] == 1);
	CHECK(mock.rpc_close_calls == 1);
	CHECK(mock.tasks_init_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_tasks_init_fail(void)
{
	setup_basic();
	mock.tasks_init_ret = -EBUSY;
	CHECK(mitee_probe(&pdev) == -EBUSY);
	CHECK(mock.tasks_init_calls == 1);
	CHECK(mock.tasks_stop_calls == 0);
	CHECK(mock.rpc_close_calls == 1);
	CHECK(mock.memory_close_calls == 1);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.idr_destroy_arg == mock.supp_ids_arg);
	CHECK(mock.pool_destroy_calls == 0);
	CHECK(mock.memunmap_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_shm_pool_fail(void)
{
	setup_basic();
	mock.shm_create_ret = -ENOMEM;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.supp_init_calls == 1);
	CHECK(mock.tasks_init_calls == 1);
	CHECK(mock.tasks_stop_calls == 1);
	CHECK(mock.set_tracker_calls == 0);
	CHECK(mock.owner_open_calls == 0);
	CHECK(mock.tee_alloc_calls == 0);
	CHECK(mock.rpc_close_calls == 1);
	CHECK(mock.memory_close_calls == 1);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.idr_destroy_arg == mock.supp_ids_arg);
	CHECK(mock.pool_destroy_calls == 0);
	CHECK(mock.memunmap_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_owner_open_fail(void)
{
	static const int seq[] = {
		EV_TASKS_STOP, EV_TEE_UNREGISTER, EV_TEE_UNREGISTER,
		EV_RPC_CLOSE, EV_MEMORY_CLOSE, EV_OWNER_CLOSE,
		EV_IDR_DESTROY, EV_POOL_DESTROY, EV_MEMUNMAP,
	};

	setup_basic();
	mock.owner_open_ret = -EIO;
	CHECK(mitee_probe(&pdev) == -EIO);
	CHECK(mock.owner_open_calls == 1);
	CHECK(mock.tasks_start_calls == 0);
	CHECK(mock.tee_alloc_calls == 0);
	CHECK(assert_sequence(seq, 9));
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.tee_unreg_dev[0] == NULL);
	CHECK(mock.tee_unreg_dev[1] == NULL);
	return 0;
}

static int test_tasks_start_fail(void)
{
	static const int seq[] = {
		EV_TASKS_STOP, EV_TEE_UNREGISTER, EV_TEE_UNREGISTER,
		EV_RPC_CLOSE, EV_MEMORY_CLOSE, EV_OWNER_CLOSE,
		EV_IDR_DESTROY, EV_POOL_DESTROY, EV_MEMUNMAP,
	};

	setup_basic();
	mock.tasks_start_ret = -ESHUTDOWN;
	CHECK(mitee_probe(&pdev) == -ESHUTDOWN);
	CHECK(mock.tasks_start_calls == 1);
	CHECK(mock.tee_alloc_calls == 0);
	CHECK(assert_sequence(seq, 9));
	CHECK(check_full_cleanup() == 0);
	return 0;
}

static int test_client_alloc_fail(void)
{
	setup_basic();
	mock.client_alloc_ret = -ENOMEM;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.tee_alloc_calls == 1);
	CHECK(mock.client_init_calls == 0);
	CHECK(mock.supp_dev_init_calls == 0);
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.tee_unreg_dev[0] == NULL);
	CHECK(mock.tee_unreg_dev[1] == NULL);
	return 0;
}

static int test_supp_alloc_fail(void)
{
	setup_basic();
	mock.supp_alloc_ret = -ENOMEM;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.tee_alloc_calls == 2);
	CHECK(mock.client_init_calls == 0);
	CHECK(mock.supp_dev_init_calls == 0);
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.tee_unreg_dev[0] == NULL);
	CHECK(mock.tee_unreg_dev[1] == &mock_client_dev);
	return 0;
}

static int test_client_device_init_fail(void)
{
	setup_basic();
	mock.client_dev_init_ret = -EINVAL;
	CHECK(mitee_probe(&pdev) == -EINVAL);
	CHECK(mock.client_init_calls == 1);
	CHECK(mock.supp_dev_init_calls == 0);
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.tee_unreg_dev[0] == &mock_supp_dev);
	CHECK(mock.tee_unreg_dev[1] == &mock_client_dev);
	return 0;
}

static int test_supp_device_init_fail(void)
{
	setup_basic();
	mock.supp_dev_init_ret = -EINVAL;
	CHECK(mitee_probe(&pdev) == -EINVAL);
	CHECK(mock.client_init_calls == 1);
	CHECK(mock.supp_dev_init_calls == 1);
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.tee_unreg_dev[0] == &mock_supp_dev);
	CHECK(mock.tee_unreg_dev[1] == &mock_client_dev);
	return 0;
}

static int test_tui_create_fail(void)
{
	setup_basic();
	nodes[0].has_tui = true;
	mock.tui_create_ret = -ENOMEM;
	CHECK(mitee_probe(&pdev) == -ENOMEM);
	CHECK(mock.tui_create_calls == 1);
	CHECK(mock.tui_parent == &pdev.dev);
	CHECK(mock.tui_owner == mock.owner_addr);
	CHECK(mock.tui_rpc == mock.rpc_addr);
	CHECK(mock.tui_unreg_calls == 0);
	CHECK(check_full_cleanup() == 0);
	return 0;
}

static int test_client_register_fail(void)
{
	static const int seq[] = {
		EV_TASKS_STOP, EV_TUI_UNREGS, EV_TEE_UNREGISTER,
		EV_TEE_UNREGISTER, EV_RPC_CLOSE, EV_MEMORY_CLOSE,
		EV_OWNER_CLOSE, EV_IDR_DESTROY, EV_POOL_DESTROY,
		EV_MEMUNMAP,
	};

	setup_basic();
	nodes[0].has_tui = true;
	mock.client_reg_ret = -EBUSY;
	CHECK(mitee_probe(&pdev) == -EBUSY);
	CHECK(mock.tee_register_calls == 1);
	CHECK(mock.tee_reg_dev[0] == &mock_client_dev);
	CHECK(mock.tee_reg_published[0]);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.tee_unreg_dev[0] == &mock_supp_dev);
	CHECK(mock.tee_unreg_dev[1] == &mock_client_dev);
	CHECK(mock.tui_unreg_calls == 1);
	CHECK(mock.tui_unreg_arg == &mock_tui_dev);
	CHECK(assert_sequence(seq, 10));
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.log_info_calls == 0);
	return 0;
}

static int test_supp_register_fail(void)
{
	setup_basic();
	nodes[0].has_tui = true;
	mock.supp_reg_ret = -EIO;
	CHECK(mitee_probe(&pdev) == -EIO);
	CHECK(mock.tee_register_calls == 2);
	CHECK(mock.tee_reg_dev[0] == &mock_client_dev);
	CHECK(mock.tee_reg_dev[1] == &mock_supp_dev);
	CHECK(mock.tee_reg_published[0]);
	CHECK(mock.tee_reg_published[1]);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.tee_unreg_dev[0] == &mock_supp_dev);
	CHECK(mock.tee_unreg_dev[1] == &mock_client_dev);
	CHECK(mock.tui_unreg_calls == 1);
	CHECK(check_full_cleanup() == 0);
	CHECK(mock.log_info_calls == 0);
	return 0;
}

static int test_cleanup_retained(void)
{
	setup_basic();
	mock.owner_open_ret = -EIO;
	mock.memory_close_ret = -EBUSY;
	mock.owner_close_ret = -EIO;
	CHECK(mitee_probe(&pdev) == -EIO);
	CHECK(mock.tasks_stop_calls == 1);
	CHECK(mock.tee_unregister_calls == 2);
	CHECK(mock.rpc_close_calls == 1);
	CHECK(mock.memory_close_calls == 1);
	CHECK(mock.owner_close_calls == 1);
	CHECK(mock.idr_destroy_calls == 1);
	CHECK(mock.pool_destroy_calls == 0);
	CHECK(mock.memunmap_calls == 0);
	CHECK(pdev.dev.refcount == 2);
	CHECK(mock.log_err_calls == 1);
	CHECK(strcmp(mock.log_err_msg,
		     "probe cleanup retained resources: memory=-16 transport=-5\n") == 0);
	reset_events();
	CHECK(mitee_probe(&pdev) == -EBUSY);
	CHECK(count_events(EV_PARSE) == 0);
	return 0;
}

static int test_success_no_tui(void)
{
	static const int seq[] = {
		EV_PARSE, EV_GET_PARENT, EV_FIND_PROP, EV_COUNT_BINDING,
		EV_SUPP_INIT, EV_OWNER_INIT, EV_MEMORY_INIT, EV_RPC_INIT,
		EV_RPC_CB, EV_RPC_CB, EV_TASKS_INIT, EV_SHM_CREATE,
		EV_SET_TRACKER, EV_OWNER_OPEN, EV_TASKS_START,
		EV_TEE_ALLOC, EV_TEE_ALLOC, EV_CLIENT_INIT,
		EV_SUPP_DEV_INIT, EV_TEE_REGISTER, EV_TEE_REGISTER,
		EV_SMC_INIT, EV_DEV_LOG,
	};
	union mitee_call_args args = {{7, 8, 9, 10, 11}};
	struct tee_shm fake_shm = {};
	struct mitee_tee *tee;
	int calls_before;
	int ret;

	setup_basic();
	CHECK(mitee_probe(&pdev) == 0);
	CHECK(assert_sequence(seq, (int)(sizeof(seq) / sizeof(seq[0]))));
	CHECK(check_success_common() == 0);
	tee = mock.tee;
	CHECK(mock.tui_create_calls == 0);
	CHECK(tee->tui == NULL);

	CHECK(mock.tracker_track(mock.tracker_data, &fake_shm) == 0);
	CHECK(mock.memory_track_calls == 1);
	CHECK(mock.tracked_reg == &tee->memory);
	CHECK(mock.tracked_shm == &fake_shm);
	mock.tracker_untrack(mock.tracker_data, &fake_shm);
	CHECK(mock.memory_untrack_calls == 1);
	CHECK(mock.tracked_reg == &tee->memory);
	CHECK(mock.tracked_shm == &fake_shm);

	mock.owner_call_ret = -EPROTO;
	ret = mitee_notify_call(&args);
	CHECK(ret == -EPROTO);
	CHECK(mock.owner_call_calls == 1);
	CHECK(mock.owner_call_owner == &tee->owner);
	CHECK(mock.owner_call_args == &args);
	CHECK(memcmp(&mock.owner_call_copy, &args, sizeof(args)) == 0);

	mitee_shutdown(&pdev);
	CHECK(!tee->published);
	CHECK(mock.tasks_stop_calls == 1);
	CHECK(mock.tasks_stop_arg == &tee->tasks);
	CHECK(mock.smc_init_calls == 2);
	CHECK(mock.smc_fn == NULL);
	CHECK(pdev.dev.driver_data == tee);
	calls_before = mock.owner_call_calls;
	CHECK(mitee_notify_call(&args) == -ENODEV);
	CHECK(mock.owner_call_calls == calls_before);
	return 0;
}

static int test_success_with_tui_and_affinity(void)
{
	static const int seq[] = {
		EV_TUI_CREATE, EV_TEE_REGISTER, EV_TEE_REGISTER,
		EV_SMC_INIT, EV_DEV_LOG,
	};
	struct mitee_tee *tee;

	setup_basic();
	__cpu_possible_mask.bits[0] = 0x3f;
	nodes[0].has_tui = true;
	nodes[0].has_binding = true;
	nodes[0].binding_count = 2;
	nodes[0].binding[0] = 1;
	nodes[0].binding[1] = 4;
	CHECK(mitee_probe(&pdev) == 0);
	CHECK(check_success_common() == 0);
	tee = mock.tee;
	CHECK(mock.affinity_mask.bits[0] == 0x12);
	CHECK(mock.tui_create_calls == 1);
	CHECK(mock.tui_parent == &pdev.dev);
	CHECK(mock.tui_owner == &tee->owner);
	CHECK(mock.tui_rpc == &tee->rpc);
	CHECK(tee->tui == &mock_tui_dev);
	CHECK(mock.tui_unreg_calls == 0);
	CHECK(assert_sequence(seq, (int)(sizeof(seq) / sizeof(seq[0]))));
	mitee_shutdown(&pdev);
	CHECK(!tee->published);
	return 0;
}

static int test_shutdown_without_drvdata(void)
{
	setup_basic();
	pdev.dev.driver_data = NULL;
	mitee_shutdown(&pdev);
	CHECK(mock.tasks_stop_calls == 0);
	CHECK(mock.smc_init_calls == 0);
	CHECK(pdev.dev.refcount == 1);
	return 0;
}

static int test_notify_without_probe(void)
{
	union mitee_call_args args = {{1, 2, 3, 4, 5}};

	setup_basic();
	CHECK(mitee_notify_call(&args) == -ENODEV);
	CHECK(mock.owner_call_calls == 0);
	return 0;
}

static int test_module_init_exit(void)
{
	struct platform_driver *drv;
	const struct of_device_id *match;

	setup_basic();
	mock.platform_register_ret = -EBUSY;
	CHECK(init_module() == -EBUSY);
	CHECK(mock.platform_register_calls == 1);
	drv = mock.driver;
	CHECK(drv != NULL);

	mock.platform_register_ret = 0;
	CHECK(init_module() == 0);
	CHECK(mock.platform_register_calls == 2);
	CHECK(mock.driver == drv);
	CHECK(drv->probe == mitee_probe);
	CHECK(drv->shutdown == mitee_shutdown);
	CHECK(strcmp(drv->driver.name, "mitee_ipc") == 0);
	CHECK(drv->driver.suppress_bind_attrs);
	match = drv->driver.of_match_table;
	CHECK(match != NULL);
	CHECK(strcmp(match[0].compatible, "xiaomi,mitee-hlos-ipc") == 0);
	CHECK(match[1].compatible[0] == '\0');

	return 0;
}

struct test_case {
	const char *name;
	int (*fn)(void);
};

static const struct test_case tests[] = {
	{ "parse_fail", test_parse_fail },
	{ "parent_missing", test_parent_missing },
	{ "no_child", test_no_child },
	{ "duplicate_child", test_duplicate_child },
	{ "nonmatch_siblings", test_nonmatch_siblings },
	{ "binding_absent_possible_mask", test_binding_absent_possible_mask },
	{ "binding_explicit", test_binding_explicit },
	{ "binding_invalid", test_binding_invalid },
	{ "alloc_fail_then_retry", test_alloc_fail_then_retry },
	{ "owner_init_fail", test_owner_init_fail },
	{ "memory_init_fail", test_memory_init_fail },
	{ "rpc_init_fail", test_rpc_init_fail },
	{ "rpc_callback_fail", test_rpc_callback_fail },
	{ "tasks_init_fail", test_tasks_init_fail },
	{ "shm_pool_fail", test_shm_pool_fail },
	{ "owner_open_fail", test_owner_open_fail },
	{ "tasks_start_fail", test_tasks_start_fail },
	{ "client_alloc_fail", test_client_alloc_fail },
	{ "supp_alloc_fail", test_supp_alloc_fail },
	{ "client_device_init_fail", test_client_device_init_fail },
	{ "supp_device_init_fail", test_supp_device_init_fail },
	{ "tui_create_fail", test_tui_create_fail },
	{ "client_register_fail", test_client_register_fail },
	{ "supp_register_fail", test_supp_register_fail },
	{ "cleanup_retained", test_cleanup_retained },
	{ "success_no_tui", test_success_no_tui },
	{ "success_with_tui_and_affinity", test_success_with_tui_and_affinity },
	{ "shutdown_without_drvdata", test_shutdown_without_drvdata },
	{ "notify_without_probe", test_notify_without_probe },
	{ "module_init_exit", test_module_init_exit },
};

int main(void)
{
	size_t i;
	int failed = 0;
	int total = (int)(sizeof(tests) / sizeof(tests[0]));

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		pid_t pid = fork();
		int status = 0;

		if (pid < 0) {
			perror("fork");
			return 2;
		}
		if (pid == 0) {
			int rc = tests[i].fn();

			_exit(rc ? 1 : 0);
		}
		if (waitpid(pid, &status, 0) < 0) {
			perror("waitpid");
			return 2;
		}
		if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
			printf("PASS %s\n", tests[i].name);
		} else {
			failed++;
			if (WIFSIGNALED(status))
				printf("FAIL %s (signal %d)\n",
				       tests[i].name, WTERMSIG(status));
			else
				printf("FAIL %s (exit %d)\n",
				       tests[i].name, WEXITSTATUS(status));
		}
	}
	printf("%d/%d tests passed\n", total - failed, total);
	return failed ? 1 : 0;
}
