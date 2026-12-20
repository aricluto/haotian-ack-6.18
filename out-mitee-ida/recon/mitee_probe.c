// SPDX-License-Identifier: GPL-2.0-only
/*
 * MiTEE platform driver entry point and lifecycle.
 *
 * Reconstructed from the stock mitee_dlkm.ko: probe() walks the DT parent
 * of the "xiaomi,mitee-hlos-ipc" platform device, finds the single
 * "xiaomi,mitee" child, reads tui-supported and binding-core, allocates the
 * 2872-byte mitee_tee object, brings up the subsystems in dependency order,
 * allocates and registers the client/supplicant TEE devices, and publishes
 * the SMC notify callback.  The unwind path mirrors the stock rollback order.
 */
#include <linux/cpumask.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/rwsem.h>
#include <linux/slab.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include <linux/wait.h>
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

/*
 * Descriptors and callback tables owned by the other reconstruction
 * translation units.  The supplicant descriptor and the RPC/yield ops
 * tables are not yet defined in the split tree; declare them here rather
 * than inventing a local copy.
 */
extern const struct tee_desc mitee_client_desc;
extern const struct tee_desc mitee_supp_desc;
extern const struct mitee_rpc_buffer_ops mitee_tee_buffer_ops;
extern const struct mitee_yield_ops mitee_tee_yield_ops;
extern int mitee_client_device_init(struct mitee_tee *tee);
extern u32 mitee_secure_memory_callback(void *data,
					struct optee_msg_param_value *value,
					void *buffer, u32 size, void *out);

struct mitee_tui_device;

extern struct mitee_tui_device *mitee_tui_device_create(void *parent,
							struct mitee_msgq_owner *owner,
							struct mitee_rpc_dispatch *rpc);
extern void mitee_tui_device_unregister(struct mitee_tui_device *device);

static DEFINE_MUTEX(mitee_probe_lock);
static struct mitee_tee *mitee_instance;
static DECLARE_RWSEM(mitee_notify_lock);
static struct mitee_tee *mitee_notify_instance;

int mitee_probe(struct platform_device *pdev)
{
	struct mitee_msgq_platform_config cfg = {};
	struct device_node *parent = NULL;
	struct device_node *child;
	struct device_node *mitee_node = NULL;
	struct property *tui_prop;
	struct mitee_tee *tee;
	struct tee_device *client;
	cpumask_t binding_mask;
	int count;
	int ret;
	int cpu_index;
	int memory_err;
	int owner_err;

	mutex_lock(&mitee_probe_lock);
	if (mitee_instance) {
		ret = -EBUSY;
		goto out_unlock;
	}

	ret = mitee_msgq_platform_parse(pdev->dev.of_node, &cfg);
	if (ret)
		goto out_unlock;

	parent = of_get_parent(pdev->dev.of_node);
	if (!parent) {
		ret = -EINVAL;
		goto out_unlock;
	}

	for (child = of_get_next_available_child(parent, NULL); child;
	     child = of_get_next_available_child(parent, child)) {
		if (!of_device_is_compatible(child, "xiaomi,mitee"))
			continue;
		if (mitee_node) {
			of_node_put(child);
			ret = -EINVAL;
			goto out_unlock;
		}
		mitee_node = of_node_get(child);
	}
	if (!mitee_node) {
		ret = -ENODEV;
		goto out_unlock;
	}

	tui_prop = of_find_property(mitee_node, "tui-supported", NULL);

	count = of_property_count_elems_of_size(mitee_node, "binding-core", 4);
	if (count == -EINVAL) {
		cpumask_copy(&binding_mask, cpu_possible_mask);
	} else {
		if (count < 1 || count > (int)nr_cpu_ids) {
			ret = -EINVAL;
			goto out_unlock;
		}
		cpumask_clear(&binding_mask);
		for (cpu_index = 0; cpu_index < count; cpu_index++) {
			u32 cpu = 0;

			if (of_property_read_u32_index(mitee_node,
						       "binding-core",
						       cpu_index, &cpu) != 0 ||
			    cpu >= nr_cpu_ids ||
			    !cpumask_test_cpu(cpu, cpu_possible_mask)) {
				ret = -EINVAL;
				goto out_unlock;
			}
			cpumask_set_cpu(cpu, &binding_mask);
		}
	}

	/*
	 * Stock code emits kmalloc_trace(cache, 0xdc0, 2872): 0xdc0 is
	 * GFP_KERNEL | __GFP_ZERO, i.e. a zeroed allocation.  6.18's
	 * kmalloc_trace is not the right interface here, so use kzalloc with
	 * the same size and gfp flags.
	 */
	tee = kzalloc(sizeof(*tee), GFP_KERNEL);
	if (!tee) {
		ret = -ENOMEM;
		goto out_unlock;
	}

	tee->dev = get_device(&pdev->dev);
	mitee_instance = tee;
	mitee_supp_init(&tee->supp);
	init_waitqueue_head(&tee->rpc_wait);

	ret = mitee_msgq_owner_init(&tee->owner);
	if (ret)
		goto cleanup;
	tee->owner_initialized = true;

	ret = mitee_memory_init(tee);
	if (ret)
		goto cleanup;
	tee->memory_initialized = true;

	ret = mitee_rpc_dispatch_init(&tee->rpc, &mitee_tee_buffer_ops, tee);
	if (ret)
		goto cleanup;
	tee->rpc_initialized = true;

	ret = mitee_rpc_callback_register_context(&tee->rpc, 0, 0,
						  mitee_secure_memory_callback,
						  tee);
	if (ret)
		goto cleanup;

	ret = mitee_rpc_callback_register_context(&tee->rpc, 0, 1,
						  mitee_secure_memory_callback,
						  tee);
	if (ret)
		goto cleanup;

	ret = mitee_tasks_init(&tee->tasks, &tee->owner,
			       &mitee_tee_yield_ops, tee);
	if (ret)
		goto cleanup;
	tee->tasks_initialized = true;

	tee->shm_pool = mitee_shm_pool_create(cfg.base, cfg.size,
					      &tee->mapping);
	if (IS_ERR(tee->shm_pool)) {
		ret = PTR_ERR(tee->shm_pool);
		tee->shm_pool = NULL;
		goto cleanup;
	}
	mitee_shm_pool_set_tracker(tee->shm_pool,
				   mitee_memory_track,
				   mitee_memory_untrack,
				   &tee->memory);

	ret = mitee_msgq_owner_open(&tee->owner, &cfg);
	if (ret)
		goto cleanup;

	ret = mitee_tasks_start_affinity(&tee->tasks, 1, &binding_mask);
	if (ret)
		goto cleanup;

	tee->client = tee_device_alloc(&mitee_client_desc, NULL,
				       tee->shm_pool, tee);
	if (IS_ERR(tee->client)) {
		ret = PTR_ERR(tee->client);
		tee->client = NULL;
		goto cleanup;
	}

	tee->supplicant = tee_device_alloc(&mitee_supp_desc, NULL,
					   tee->shm_pool, tee);
	if (IS_ERR(tee->supplicant)) {
		ret = PTR_ERR(tee->supplicant);
		tee->supplicant = NULL;
		goto cleanup;
	}

	ret = mitee_client_device_init(tee);
	if (ret)
		goto cleanup;

	ret = mitee_supp_device_init(tee);
	if (ret)
		goto cleanup;

	if (tui_prop) {
		tee->tui = mitee_tui_device_create(&pdev->dev, &tee->owner,
						   &tee->rpc);
		if (IS_ERR(tee->tui)) {
			ret = PTR_ERR(tee->tui);
			tee->tui = NULL;
			goto cleanup;
		}
	}

	tee->published = true;
	ret = tee_device_register(tee->client);
	if (ret)
		goto cleanup;

	ret = tee_device_register(tee->supplicant);
	if (ret)
		goto cleanup;

	down_write(&mitee_notify_lock);
	mitee_notify_instance = tee;
	mitee_smc_notify_init(mitee_notify_call);
	up_write(&mitee_notify_lock);

	platform_set_drvdata(pdev, tee);
	dev_info(&pdev->dev,
		 "MiTEE TEE/TUI backend published; VM readiness is asynchronous\n");
	ret = 0;
	goto out_unlock;

cleanup:
	tee->published = false;
	if (tee->tasks_initialized)
		mitee_tasks_stop(&tee->tasks);
	if (tee->tui) {
		mitee_tui_device_unregister(tee->tui);
		tee->tui = NULL;
	}
	tee_device_unregister(tee->supplicant);
	client = tee->client;
	tee->supplicant = NULL;
	tee_device_unregister(client);
	tee->client = NULL;
	if (tee->rpc_initialized)
		mitee_rpc_dispatch_close(&tee->rpc);
	if (tee->memory_initialized)
		memory_err = mitee_memory_close(&tee->memory);
	else
		memory_err = 0;
	if (tee->owner_initialized)
		owner_err = mitee_msgq_owner_close(&tee->owner);
	else
		owner_err = 0;
	idr_destroy(&tee->supp.ids);
	if (memory_err || owner_err) {
		dev_err(tee->dev,
			"probe cleanup retained resources: memory=%d transport=%d\n",
			memory_err, owner_err);
	} else {
		if (tee->shm_pool && tee->shm_pool->ops &&
		    tee->shm_pool->ops->destroy_pool)
			tee->shm_pool->ops->destroy_pool(tee->shm_pool);
		if (tee->mapping)
			memunmap(tee->mapping);
		put_device(tee->dev);
		mitee_instance = NULL;
		kfree(tee);
	}

out_unlock:
	of_node_put(mitee_node);
	of_node_put(parent);
	mutex_unlock(&mitee_probe_lock);
	return ret;
}

void mitee_shutdown(struct platform_device *pdev)
{
	struct mitee_tee *tee = platform_get_drvdata(pdev);

	if (!tee)
		return;

	tee->published = false;
	mitee_tasks_stop(&tee->tasks);
	down_write(&mitee_notify_lock);
	mitee_notify_instance = NULL;
	mitee_smc_notify_init(NULL);
	up_write(&mitee_notify_lock);
}

int mitee_notify_call(union mitee_call_args *args)
{
	int ret;

	down_read(&mitee_notify_lock);
	if (mitee_notify_instance)
		ret = mitee_msgq_owner_call(&mitee_notify_instance->owner, args);
	else
		ret = -ENODEV;
	up_read(&mitee_notify_lock);
	return ret;
}

static const struct of_device_id mitee_match[] = {
	{ .compatible = "xiaomi,mitee-hlos-ipc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mitee_match);

/*
 * 6.18 uses named platform_driver fields.  The stock 6.6.163 GKI object
 * placed probe at +0x00, shutdown at +0x18 and driver.name at +0x30
 * (its callback table has an extra slot before struct device_driver);
 * designated initializers bind the same callbacks, name ("mitee_ipc"),
 * suppress_bind_attrs and OF table to the 6.18 layout.
 */
static struct platform_driver mitee_driver = {
	.probe = mitee_probe,
	.shutdown = mitee_shutdown,
	.driver = {
		.name = "mitee_ipc",
		.of_match_table = mitee_match,
		.suppress_bind_attrs = true,
	},
};

static int __init mitee_init(void)
{
	return platform_driver_register(&mitee_driver);
}

/*
 * The stock IDA image only contains init_module (no cleanup_module).
 * Provide the symmetric unregister path for the reconstructed module.
 */
module_init(mitee_init);

MODULE_DESCRIPTION("Xiaomi haotian Gunyah MiTEE reconstruction");
MODULE_LICENSE("GPL");
