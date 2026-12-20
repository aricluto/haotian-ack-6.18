#ifndef _FAKE_PLATFORM_DEVICE_H
#define _FAKE_PLATFORM_DEVICE_H
#include <linux/device.h>
struct platform_device {
	struct device dev;
	void *driver_data;
};
static inline void *platform_get_drvdata(const struct platform_device *pdev)
{
	return pdev ? pdev->driver_data : NULL;
}
static inline void platform_set_drvdata(struct platform_device *pdev,
					void *data)
{
	if (pdev)
		pdev->driver_data = data;
}
#endif
