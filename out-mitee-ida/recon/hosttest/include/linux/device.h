#ifndef _FAKE_DEVICE_H
#define _FAKE_DEVICE_H
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <linux/err.h>
#include <linux/types.h>

struct class {
	int dummy;
};

struct device {
	int dummy;
	struct device *parent;
	dev_t devt;
	const struct class *class;
	void (*release)(struct device *);
	char name[32];
	int refcount;
};

struct class *hosttest_class_create(const char *name)
	__attribute__((weak));
void hosttest_class_destroy(const struct class *cls)
	__attribute__((weak));

static inline struct class *class_create(const char *name)
{
	if (hosttest_class_create)
		return hosttest_class_create(name);
	{
		struct class *cls = calloc(1, sizeof(*cls));

		return cls ? cls : ERR_PTR(-ENOMEM);
	}
}

static inline void class_destroy(const struct class *cls)
{
	if (hosttest_class_destroy)
		hosttest_class_destroy(cls);
	else
		free((void *)cls);
}

static inline void device_initialize(struct device *dev)
{
	if (dev->refcount == 0)
		dev->refcount = 1;
}

static inline void get_device(struct device *dev)
{
	dev->refcount++;
}

static inline void put_device(struct device *dev)
{
	if (--dev->refcount == 0 && dev->release)
		dev->release(dev);
}

static inline int dev_set_name(struct device *dev, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(dev->name, sizeof(dev->name), fmt, ap);
	va_end(ap);
	return 0;
}

#define dev_warn(dev, fmt, ...) do { (void)(dev); } while (0)
#define dev_err(dev, fmt, ...) do { (void)(dev); } while (0)
#endif
