/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal no-op IPC logging compatibility header for haotian ACK 6.18.
 * The vendor qcom_ipc_logging/minidump stack is not part of Phase 1A; USB
 * debug logging becomes a no-op without changing control flow.
 */
#ifndef __SOC_QCOM_IPC_LOGGING_H
#define __SOC_QCOM_IPC_LOGGING_H

#include <linux/types.h>

#define MAX_MSG_SIZE 255

static inline void *ipc_log_context_create(int max_num_pages,
					   const char *name, int flags)
{
	return NULL;
}

static inline void ipc_log_context_destroy(void *ctxt) { }

static inline void ipc_log_string(void *ctxt, const char *fmt, ...) { }

#endif /* __SOC_QCOM_IPC_LOGGING_H */
