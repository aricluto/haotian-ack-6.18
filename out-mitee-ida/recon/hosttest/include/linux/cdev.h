#ifndef _FAKE_CDEV_H
#define _FAKE_CDEV_H
#include <linux/fs.h>

struct device;
struct module;

struct cdev {
	struct module *owner;
	const struct file_operations *ops;
};

int hosttest_cdev_device_add(struct cdev *cdev, struct device *dev)
	__attribute__((weak));
void hosttest_cdev_device_del(struct cdev *cdev, struct device *dev)
	__attribute__((weak));

static inline void cdev_init(struct cdev *cdev,
			     const struct file_operations *fops)
{
	cdev->ops = fops;
}

static inline int cdev_device_add(struct cdev *cdev, struct device *dev)
{
	if (hosttest_cdev_device_add)
		return hosttest_cdev_device_add(cdev, dev);
	return 0;
}

static inline void cdev_device_del(struct cdev *cdev, struct device *dev)
{
	if (hosttest_cdev_device_del)
		hosttest_cdev_device_del(cdev, dev);
}
#endif
