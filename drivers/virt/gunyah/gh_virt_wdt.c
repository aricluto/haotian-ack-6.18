// SPDX-License-Identifier: GPL-2.0-only
/*
 * Standalone Gunyah Virtual Watchdog driver for Qualcomm ACK 6.18 bring-up.
 */

#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/panic_notifier.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#define VIRT_WDT_CONTROL \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL, ARM_SMCCC_SMC_32, \
			   ARM_SMCCC_OWNER_VENDOR_HYP, 0x0005)
#define VIRT_WDT_STATUS \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL, ARM_SMCCC_SMC_32, \
			   ARM_SMCCC_OWNER_VENDOR_HYP, 0x0006)
#define VIRT_WDT_PET \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL, ARM_SMCCC_SMC_32, \
			   ARM_SMCCC_OWNER_VENDOR_HYP, 0x0007)
#define VIRT_WDT_SET_TIME \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL, ARM_SMCCC_SMC_32, \
			   ARM_SMCCC_OWNER_VENDOR_HYP, 0x0008)

#define VIRT_WDT_NO_CHANGE	0xFFFF
#define DEFAULT_BARK_TIME_MS	20000
#define DEFAULT_BITE_TIME_MS	24000
#define DEFAULT_PET_TIME_MS	10000

struct gh_virt_wdt {
	struct device *dev;
	struct delayed_work pet_work;
	struct notifier_block panic_blk;
	u32 pet_time_ms;
	bool enabled;
};

static struct gh_virt_wdt *gh_wdt_global;

static struct arm_smccc_res gh_wdt_call(u32 smc_id, u32 arg1, u16 arg2, u16 arg3)
{
	struct arm_smccc_res res;

	if (smc_id == VIRT_WDT_SET_TIME)
		arm_smccc_1_1_smc(smc_id, arg2, arg3, &res);
	else
		arm_smccc_1_1_smc(smc_id, arg1, &res);

	return res;
}

static void gh_wdt_pet_work(struct work_struct *work)
{
	struct gh_virt_wdt *wdt = container_of(to_delayed_work(work),
					       struct gh_virt_wdt, pet_work);

	if (!READ_ONCE(wdt->enabled))
		return;

	gh_wdt_call(VIRT_WDT_PET, 0, 0, 0);
	schedule_delayed_work(&wdt->pet_work, msecs_to_jiffies(wdt->pet_time_ms));
}

static int gh_wdt_panic_notify(struct notifier_block *nb, unsigned long action, void *data)
{
	struct gh_virt_wdt *wdt = container_of(nb, struct gh_virt_wdt, panic_blk);
	struct arm_smccc_res res;

	dev_err(wdt->dev, "gh-watchdog: Causing a QCOM Apps Watchdog bite!\n");
	res = gh_wdt_call(VIRT_WDT_STATUS, 0, 0, 0);
	if (!res.a0) {
		dev_err(wdt->dev,
			"vWdog-CTL: %lu, vWdog-time since last pet: %lu, vWdog-expired status: %lu\n",
			res.a1 & 1, res.a2, (res.a1 >> 31) & 1);
	}

	gh_wdt_call(VIRT_WDT_CONTROL, 3, 0, 0);
	gh_wdt_call(VIRT_WDT_SET_TIME, 0, VIRT_WDT_NO_CHANGE, 1);
	gh_wdt_call(VIRT_WDT_PET, 0, 0, 0);
	mdelay(5000);

	return NOTIFY_DONE;
}

static int gh_wdt_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct gh_virt_wdt *wdt;
	struct arm_smccc_res res;
	u32 bark_ms = DEFAULT_BARK_TIME_MS;
	u32 bite_ms = DEFAULT_BITE_TIME_MS;
	u32 pet_ms = DEFAULT_PET_TIME_MS;
	u16 bark_u16, bite_u16;

	wdt = devm_kzalloc(dev, sizeof(*wdt), GFP_KERNEL);
	if (!wdt)
		return -ENOMEM;

	of_property_read_u32(np, "qcom,bark-time", &bark_ms);
	of_property_read_u32(np, "qcom,bite-time", &bite_ms);
	of_property_read_u32(np, "qcom,pet-time", &pet_ms);

	bark_u16 = min_t(u32, bark_ms, 0xFFFE);
	bite_u16 = min_t(u32, bite_ms, 0xFFFE);
	if (pet_ms == 0 || pet_ms >= bite_u16)
		pet_ms = max_t(u32, bite_u16 / 2, 1000);

	wdt->dev = dev;
	wdt->pet_time_ms = pet_ms;
	INIT_DELAYED_WORK(&wdt->pet_work, gh_wdt_pet_work);

	res = gh_wdt_call(VIRT_WDT_SET_TIME, 0, bark_u16, bite_u16);
	if (res.a0)
		dev_warn(dev, "gh-watchdog: SET_TIME failed hret=%ld\n", (long)res.a0);

	res = gh_wdt_call(VIRT_WDT_CONTROL, 3, 0, 0);
	if (res.a0) {
		dev_err(dev, "gh-watchdog: enable failed hret=%ld\n", (long)res.a0);
		return -ENODEV;
	}
	gh_wdt_call(VIRT_WDT_PET, 0, 0, 0);
	wdt->enabled = true;

	platform_set_drvdata(pdev, wdt);
	gh_wdt_global = wdt;

	wdt->panic_blk.notifier_call = gh_wdt_panic_notify;
	wdt->panic_blk.priority = INT_MIN + 1;
	atomic_notifier_chain_register(&panic_notifier_list, &wdt->panic_blk);

	schedule_delayed_work(&wdt->pet_work, msecs_to_jiffies(wdt->pet_time_ms));
	dev_info(dev, "gh-watchdog: enabled bark=%ums bite=%ums pet=%ums\n",
		 bark_u16, bite_u16, wdt->pet_time_ms);

	return 0;
}

static void gh_wdt_disable(struct gh_virt_wdt *wdt)
{
	if (!wdt)
		return;

	if (xchg(&gh_wdt_global, NULL) == wdt)
		atomic_notifier_chain_unregister(&panic_notifier_list, &wdt->panic_blk);

	WRITE_ONCE(wdt->enabled, false);
	cancel_delayed_work_sync(&wdt->pet_work);
	gh_wdt_call(VIRT_WDT_CONTROL, 2, 0, 0);
}

static void gh_wdt_remove(struct platform_device *pdev)
{
	gh_wdt_disable(platform_get_drvdata(pdev));
}

static void gh_wdt_shutdown(struct platform_device *pdev)
{
	gh_wdt_disable(platform_get_drvdata(pdev));
}

static const struct of_device_id gh_wdt_match_table[] = {
	{ .compatible = "qcom,gh-watchdog" },
	{ .compatible = "qcom,hh-watchdog" },
	{}
};
MODULE_DEVICE_TABLE(of, gh_wdt_match_table);

static struct platform_driver gh_wdt_driver = {
	.probe = gh_wdt_probe,
	.remove = gh_wdt_remove,
	.shutdown = gh_wdt_shutdown,
	.driver = {
		.name = "gh-watchdog",
		.of_match_table = gh_wdt_match_table,
	},
};
module_platform_driver(gh_wdt_driver);

MODULE_DESCRIPTION("QCOM Gunyah Virtual Watchdog Driver");
MODULE_LICENSE("GPL");
