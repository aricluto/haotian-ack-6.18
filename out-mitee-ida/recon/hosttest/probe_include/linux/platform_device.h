#ifndef _HOSTTEST_PROBE_PLATFORM_DEVICE_H
#define _HOSTTEST_PROBE_PLATFORM_DEVICE_H

#include <linux/device.h>
#include <linux/module.h>
#include <linux/of.h>

struct pm_message {
	int event;
};
typedef struct pm_message pm_message_t;

struct device_driver {
	const char *name;
	struct module *owner;
	const struct of_device_id *of_match_table;
	bool suppress_bind_attrs;
};

struct platform_device {
	struct device dev;
};

struct platform_driver {
	int (*probe)(struct platform_device *);
	void (*remove)(struct platform_device *);
	void (*shutdown)(struct platform_device *);
	int (*suspend)(struct platform_device *, pm_message_t state);
	int (*resume)(struct platform_device *);
	struct device_driver driver;
};

static inline void *platform_get_drvdata(const struct platform_device *pdev)
{
	return pdev ? pdev->dev.driver_data : NULL;
}

static inline void platform_set_drvdata(struct platform_device *pdev,
					void *data)
{
	if (pdev)
		pdev->dev.driver_data = data;
}

int __platform_driver_register(struct platform_driver *drv,
			       struct module *owner);
void platform_driver_unregister(struct platform_driver *drv);

#define platform_driver_register(drv) \
	__platform_driver_register((drv), THIS_MODULE)

#endif
