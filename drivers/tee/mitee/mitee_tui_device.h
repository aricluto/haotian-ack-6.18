/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TUI_DEVICE_H
#define _MITEE_TUI_DEVICE_H

#include "mitee_msgq_owner.h"
#include "mitee_tui.h"

struct device;
struct mitee_tui_device;

/* Publish only after owner/backend initialization; caller retains both. */
struct mitee_tui_device *mitee_tui_device_create(struct device *parent,
						 struct mitee_msgq_owner *owner,
						 struct mitee_rpc_dispatch *rpc);
/* Also call dispatch_cancel before tasks_stop; this only wakes TUI waiters. */
void mitee_tui_device_cancel(struct mitee_tui_device *device);
/* Once, after tasks_stop/owner quiesce, before dispatch/owner backing release. */
void mitee_tui_device_unregister(struct mitee_tui_device *device);
#endif
