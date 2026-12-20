/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_PROBE_H
#define _MITEE_PROBE_H

#include <linux/types.h>

struct platform_device;
union mitee_call_args;

int mitee_probe(struct platform_device *pdev);
void mitee_shutdown(struct platform_device *pdev);
int mitee_notify_call(union mitee_call_args *args);

#endif
