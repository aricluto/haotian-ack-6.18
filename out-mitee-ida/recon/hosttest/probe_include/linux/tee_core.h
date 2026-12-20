#ifndef _HOSTTEST_PROBE_TEE_CORE_H
#define _HOSTTEST_PROBE_TEE_CORE_H

#include_next <linux/tee_core.h>

struct device;

struct tee_device *tee_device_alloc(const struct tee_desc *teedesc,
				    struct device *dev,
				    struct tee_shm_pool *pool,
				    void *driver_data);
int tee_device_register(struct tee_device *teedev);
void tee_device_unregister(struct tee_device *teedev);

#endif
