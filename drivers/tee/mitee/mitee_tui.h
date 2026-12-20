/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TUI_H
#define _MITEE_TUI_H

#include <linux/completion.h>
#include "mitee_rpc_dispatch.h"
#include "mitee_tui_shm.h"
#include "mitee_tui_uapi.h"

#define MITEE_TUI_OK 0U
#define MITEE_TUI_UNKNOWN 1U
#define MITEE_TUI_INTERNAL 3U
#define MITEE_TUI_BAD_PARAMETERS 5U
#define MITEE_TUI_TIMEOUT 8U
#define MITEE_TUI_GET_SCREEN 1U
#define MITEE_TUI_OPEN 2U
#define MITEE_TUI_CLOSE 3U
#define MITEE_TUI_GET_FONT 4U

struct mitee_tui_screen {
	u64 width;
	u64 height;
	u32 vendor;
	u32 reserved;
	u64 address;
};

struct mitee_tui {
	struct mutex call_lock; /* Serializes callback and font transfer state. */
	struct mutex lock; /* User request, ACK, event and cancellation state. */
	struct completion response_ready;
	wait_queue_head_t event;
	struct mitee_tui_shm_pool *pool;
	struct mitee_tui_shm *font;
	u64 font_size;
	struct mitee_tui_response response;
	u32 command;
	unsigned int clients;
	bool pending;
	bool acknowledged;
	bool event_active;
	bool closed;
};

void mitee_tui_init(struct mitee_tui *tui, struct mitee_tui_shm_pool *pool);
int mitee_tui_client_open(struct mitee_tui *tui);
void mitee_tui_client_release(struct mitee_tui *tui);
/* Stock poll consumes its event; WAITCMD reads the pending command without wait. */
int mitee_tui_poll_event(struct mitee_tui *tui);
int mitee_tui_receive(struct mitee_tui *tui, struct mitee_tui_command *command);
int mitee_tui_ack(struct mitee_tui *tui, const struct mitee_tui_response *response);
u32 mitee_tui_rpc(void *data, struct optee_msg_param_value *value,
		  void *buffer, u32 size, u32 *size_out);
/* Call alongside dispatch_cancel before tasks_stop; no registry/call lock. */
void mitee_tui_cancel(struct mitee_tui *tui);
/* After callback unregister/drain, before the font pool is closed. */
void mitee_tui_close(struct mitee_tui *tui);
#endif
