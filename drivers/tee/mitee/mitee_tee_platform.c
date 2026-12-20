// SPDX-License-Identifier: GPL-2.0-only
/* Haotian xiaomi,mitee configuration and xiaomi,mitee-hlos-ipc transport. */
#include <linux/cpu.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/rwsem.h>
#include "mitee_tee.h"
#include "mitee_shm_pool.h"

/* Stock has one global transport and fixed TUI device names. */
static DEFINE_MUTEX(mitee_probe_lock);
static struct mitee_tee *mitee_instance;
static DECLARE_RWSEM(mitee_notify_lock);
static struct mitee_tee *mitee_notify_instance;

static int mitee_notify_call(union mitee_call_args *args)
{
	int ret = -ENODEV;

	down_read(&mitee_notify_lock);
	if (mitee_notify_instance)
		ret = mitee_msgq_owner_call(&mitee_notify_instance->owner, args);
	up_read(&mitee_notify_lock);
	return ret;
}

static int mitee_read_config(struct device_node *ipc, cpumask_t *mask, bool *tui)
{
	struct device_node *parent = of_get_parent(ipc), *child, *config = NULL;
	u32 cpu;
	int count, n, ret = 0;

	if (!parent)
		return -EINVAL;
	for_each_available_child_of_node(parent, child) {
		if (!of_device_is_compatible(child, "xiaomi,mitee"))
			continue;
		if (config) {
			of_node_put(child);
			ret = -EINVAL;
			break;
		}
		config = of_node_get(child);
	}
	of_node_put(parent);
	if (ret || !config) {
		ret = ret ?: -ENODEV;
		goto out;
	}
	*tui = of_property_read_bool(config, "tui-supported");
	cpumask_clear(mask);
	count = of_property_count_u32_elems(config, "binding-core");
	if (count == -EINVAL) {
		cpumask_copy(mask, cpu_possible_mask);
		goto out;
	}
	if (count <= 0 || count > nr_cpu_ids) {
		ret = -EINVAL;
		goto out;
	}
	for (n = 0; n < count; n++) {
		ret = of_property_read_u32_index(config, "binding-core", n, &cpu);
		if (ret || cpu >= nr_cpu_ids || !cpu_possible(cpu)) {
			ret = -EINVAL;
			goto out;
		}
		cpumask_set_cpu(cpu, mask);
	}
out:
	of_node_put(config);
	return ret;
}

/* Failure path only. Failed grants must keep backing, page refs and code alive. */
static void mitee_probe_unwind(struct mitee_tee *tee)
{
	int memory_error = 0, owner_error = 0;

	WRITE_ONCE(tee->ready, false);
	if (tee->tasks_initialized)
		mitee_tasks_stop(&tee->tasks);
	if (tee->tui) {
		mitee_tui_device_unregister(tee->tui);
		tee->tui = NULL;
	}
	tee_device_unregister(tee->supplicant);
	tee->supplicant = NULL;
	tee_device_unregister(tee->client);
	tee->client = NULL;
	if (tee->rpc_initialized)
		mitee_rpc_dispatch_close(&tee->rpc);
	if (tee->memory_initialized)
		memory_error = mitee_memory_close(&tee->memory);
	if (tee->owner_initialized)
		owner_error = mitee_msgq_owner_close(&tee->owner);
	idr_destroy(&tee->supp.ids);
	if (memory_error || owner_error) {
		dev_err(tee->dev, "probe cleanup retained resources: memory=%d transport=%d\n",
			memory_error, owner_error);
		return;
	}
	if (tee->pool)
		tee_shm_pool_free(tee->pool);
	if (tee->mapping)
		memunmap(tee->mapping);
	put_device(tee->dev);
	mitee_instance = NULL;
	kfree(tee);
}

static int mitee_probe(struct platform_device *pdev)
{
	struct mitee_msgq_platform_config config;
	struct mitee_tee *tee;
	cpumask_t mask;
	bool tui;
	int ret;

	mutex_lock(&mitee_probe_lock);
	if (mitee_instance) {
		ret = -EBUSY;
		goto unlock;
	}
	ret = mitee_msgq_platform_parse(pdev->dev.of_node, &config);
	if (ret)
		goto unlock;
	ret = mitee_read_config(pdev->dev.of_node, &mask, &tui);
	if (ret)
		goto unlock;
	tee = kzalloc(sizeof(*tee), GFP_KERNEL);
	if (!tee) {
		ret = -ENOMEM;
		goto unlock;
	}
	tee->dev = get_device(&pdev->dev);
	mitee_instance = tee;
	mitee_supp_init(&tee->supp);
	init_waitqueue_head(&tee->rpc_wait);
	ret = mitee_msgq_owner_init(&tee->owner);
	if (ret)
		goto unwind;
	tee->owner_initialized = true;
	ret = mitee_memory_init(tee);
	if (ret)
		goto unwind;
	tee->memory_initialized = true;
	ret = mitee_rpc_dispatch_init(&tee->rpc, &mitee_tee_buffer_ops, tee);
	if (ret)
		goto unwind;
	tee->rpc_initialized = true;
	ret = mitee_rpc_callback_register_context(&tee->rpc, 0, 0,
						  mitee_secure_memory_callback, tee);
	if (!ret)
		ret = mitee_rpc_callback_register_context(&tee->rpc, 0, 1,
							  mitee_secure_memory_callback, tee);
	if (ret)
		goto unwind;
	ret = mitee_tasks_init(&tee->tasks, &tee->owner, &mitee_tee_yield_ops, tee);
	if (ret)
		goto unwind;
	tee->tasks_initialized = true;
	tee->pool = mitee_shm_pool_create(config.pa, config.size, &tee->mapping);
	if (IS_ERR(tee->pool)) {
		ret = PTR_ERR(tee->pool);
		tee->pool = NULL;
		goto unwind;
	}
	mitee_shm_pool_set_tracker(tee->pool, mitee_memory_track, mitee_memory_untrack,
				   &tee->memory);
	ret = mitee_msgq_owner_open(&tee->owner, &config);
	if (ret)
		goto unwind;
	ret = mitee_tasks_start_affinity(&tee->tasks, 1, &mask);
	if (ret)
		goto unwind;
	/* Stock exposes the TEE class devices under /sys/devices/virtual/tee. */
	tee->client = tee_device_alloc(&mitee_client_desc, NULL, tee->pool, tee);
	if (IS_ERR(tee->client)) {
		ret = PTR_ERR(tee->client);
		tee->client = NULL;
		goto unwind;
	}
	tee->supplicant = tee_device_alloc(&mitee_supp_desc, NULL, tee->pool, tee);
	if (IS_ERR(tee->supplicant)) {
		ret = PTR_ERR(tee->supplicant);
		tee->supplicant = NULL;
		goto unwind;
	}
	ret = mitee_client_device_init(tee);
	if (ret)
		goto unwind;
	ret = mitee_supp_device_init(tee);
	if (ret)
		goto unwind;
	if (tui) {
		tee->tui = mitee_tui_device_create(&pdev->dev, &tee->owner, &tee->rpc);
		if (IS_ERR(tee->tui)) {
			ret = PTR_ERR(tee->tui);
			tee->tui = NULL;
			goto unwind;
		}
	}
	/* All callbacks, registry and workers are initialized before TEE open. */
	WRITE_ONCE(tee->ready, true);
	ret = tee_device_register(tee->client);
	if (!ret)
		ret = tee_device_register(tee->supplicant);
	if (ret)
		goto unwind;
	down_write(&mitee_notify_lock);
	mitee_notify_instance = tee;
	mitee_smc_notify_init(mitee_notify_call);
	up_write(&mitee_notify_lock);
	platform_set_drvdata(pdev, tee);
	dev_info(&pdev->dev, "MiTEE TEE/TUI backend published; VM readiness is asynchronous\n");
	goto unlock;
unwind:
	mitee_probe_unwind(tee);
unlock:
	mutex_unlock(&mitee_probe_lock);
	return ret;
}

static void mitee_shutdown(struct platform_device *pdev)
{
	struct mitee_tee *tee = platform_get_drvdata(pdev);

	if (!tee)
		return;
	WRITE_ONCE(tee->ready, false);
	mitee_tasks_stop(&tee->tasks);
	down_write(&mitee_notify_lock);
	mitee_notify_instance = NULL;
	mitee_smc_notify_init(NULL);
	up_write(&mitee_notify_lock);
	/* No page or reserved-memory release without confirmed peer relinquish. */
}

static const struct of_device_id mitee_match[] = {
	{ .compatible = "xiaomi,mitee-hlos-ipc" },
	{}
};
MODULE_DEVICE_TABLE(of, mitee_match);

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
module_init(mitee_init);
/* No module_exit: VM-owned grants cannot yet be guaranteed reclaimable on unload. */
MODULE_DESCRIPTION("Xiaomi haotian Gunyah MiTEE reconstruction");
MODULE_LICENSE("GPL");
