/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TEE_H
#define _MITEE_TEE_H
#include <linux/device.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_memory.h"
#include "mitee_msgq_owner.h"
#include "mitee_rpc.h"
#include "mitee_supp.h"
#include "mitee_tasks.h"

struct mitee_tui;

struct mitee_tee {
	struct device *dev;
	struct mitee_msgq_owner owner;
	struct mitee_tasks tasks;
	struct mitee_rpc_dispatch rpc;
	struct mitee_supp supp;
	struct mitee_shm_registry memory;
	struct tee_shm_pool *shm_pool;
	struct tee_device *client;
	void *client_fops;
	struct tee_device *supplicant;
	void *tui;
	wait_queue_head_t rpc_wait;
	bool rpc_cancelled;
	void *mapping;
	bool published;
	bool tasks_initialized;
	bool owner_initialized;
	bool rpc_initialized;
	bool memory_initialized;
};

#endif
