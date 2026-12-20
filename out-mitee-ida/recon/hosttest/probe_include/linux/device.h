#ifndef _HOSTTEST_PROBE_DEVICE_H
#define _HOSTTEST_PROBE_DEVICE_H

#include <linux/types.h>

struct device_node;

struct device {
	struct device_node *of_node;
	void *driver_data;
	int refcount;
	void (*release)(struct device *);
};

static inline struct device *get_device(struct device *dev)
{
	if (dev)
		dev->refcount++;
	return dev;
}

static inline void put_device(struct device *dev)
{
	if (!dev)
		return;
	if (--dev->refcount == 0 && dev->release)
		dev->release(dev);
}

int hosttest_dev_log(int level, struct device *dev, const char *fmt, ...);

#define dev_info(dev, fmt, ...) \
	hosttest_dev_log(0, (dev), fmt, ##__VA_ARGS__)
#define dev_err(dev, fmt, ...) \
	hosttest_dev_log(1, (dev), fmt, ##__VA_ARGS__)

#endif
