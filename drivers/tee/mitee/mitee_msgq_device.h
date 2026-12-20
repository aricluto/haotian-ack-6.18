/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_MSGQ_DEVICE_H
#define _MITEE_MSGQ_DEVICE_H

#include <linux/device.h>
#include <linux/tee_core.h>
#include "mitee_msgq_owner.h"

/* Explicitly owned probe context; retained cleanup must never use devres. */
struct mitee_msgq_device {
	struct mutex lock; /* Serializes open/close and retained resources. */
	struct mitee_msgq_owner owner;
	struct device *dev;
	struct tee_shm_pool *pool;
	struct tee_device *client;
	struct tee_device *supp;
	void *mapping;
	void *driver_data;
	void (*stop_users)(void *driver_data);
	bool initialized;
	int cleanup_error;
};

/* Once per new context; caller excludes future entrants before freeing it. */
int mitee_msgq_device_init(struct mitee_msgq_device *ctx);
/* Fully initialized RPC/session state and real descriptor callbacks required. */
int mitee_msgq_device_open(struct mitee_msgq_device *ctx, struct device *dev,
			   const struct tee_desc *client,
			   const struct tee_desc *supp, void *driver_data,
			   void (*stop_users)(void *driver_data));
/*
 * Retain ctx, driver_data and callback code on cleanup error; close may retry.
 * stop_users cancels RPC/supplicant waits, including partially prepared startup.
 * Callbacks must not reenter device lifecycle APIs. Drain independent SHM users.
 */
int mitee_msgq_device_close(struct mitee_msgq_device *ctx);
#endif
