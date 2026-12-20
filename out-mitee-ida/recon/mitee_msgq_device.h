/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_DEVICE_H
#define _MITEE_MSGQ_DEVICE_H
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include "mitee_msgq_owner.h"

struct mitee_msgq_device {
	struct mutex lock;
	struct mitee_msgq_owner owner;
	struct device *dev;
	struct tee_shm_pool *shm_pool;
	struct tee_device *client;
	struct tee_device *supp;
	void *mapping;
	void *driver_data;
	void (*stop_users)(void *driver_data);
	bool initialized;
	int cleanup_error;
};

int mitee_msgq_device_init(struct mitee_msgq_device *ctx);
int mitee_msgq_device_open(struct mitee_msgq_device *ctx, struct device *dev,
			   const struct tee_desc *client_desc,
			   const struct tee_desc *supp_desc,
			   void *driver_data, void (*stop_users)(void *));
int mitee_msgq_device_close_locked(struct mitee_msgq_device *ctx);
int mitee_msgq_device_close(struct mitee_msgq_device *ctx);

#endif
