/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _CNSS_UTILS_LIFECYCLE_H
#define _CNSS_UTILS_LIFECYCLE_H

#ifdef CONFIG_CNSS_OUT_OF_TREE
#include "cnss_utils.h"
#else
#include <net/cnss_utils.h>
#endif

/* Process context; must not be called from the callback being removed. */
int cnss_utils_unregister_status_notifier(enum cnss_status_type status_type,
					  cnss_utils_status_update callback,
					  void *context);

#endif
