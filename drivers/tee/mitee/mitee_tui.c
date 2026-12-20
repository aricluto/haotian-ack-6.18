// SPDX-License-Identifier: GPL-2.0-only
/* Recovered from haotian send_cmd_to_user and tui_process_tuisvc_callback. */
#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/limits.h>
#include <linux/string.h>
#include "mitee_tui.h"

void mitee_tui_init(struct mitee_tui *tui, struct mitee_tui_shm_pool *pool)
{
	memset(tui, 0, sizeof(*tui));
	mutex_init(&tui->call_lock);
	mutex_init(&tui->lock);
	init_completion(&tui->response_ready);
	init_waitqueue_head(&tui->event);
	tui->pool = pool;
}

int mitee_tui_client_open(struct mitee_tui *tui)
{
	int ret = 0;

	mutex_lock(&tui->lock);
	if (tui->closed)
		ret = -ESHUTDOWN;
	else if (tui->clients == UINT_MAX)
		ret = -EOVERFLOW;
	else
		tui->clients++;
	mutex_unlock(&tui->lock);
	return ret;
}

void mitee_tui_client_release(struct mitee_tui *tui)
{
	mutex_lock(&tui->lock);
	if (tui->clients && !--tui->clients && tui->pending) {
		WRITE_ONCE(tui->closed, true);
		complete_all(&tui->response_ready);
		wake_up_all(&tui->event);
	}
	mutex_unlock(&tui->lock);
}

int mitee_tui_poll_event(struct mitee_tui *tui)
{
	int ret;

	mutex_lock(&tui->lock);
	ret = tui->closed ? -ESHUTDOWN : tui->event_active;
	tui->event_active = false;
	mutex_unlock(&tui->lock);
	return ret;
}

int mitee_tui_receive(struct mitee_tui *tui, struct mitee_tui_command *command)
{
	int ret = 0;

	mutex_lock(&tui->lock);
	if (tui->closed)
		ret = -ESHUTDOWN;
	else
		command->id = tui->command;
	mutex_unlock(&tui->lock);
	return ret;
}

int mitee_tui_ack(struct mitee_tui *tui, const struct mitee_tui_response *response)
{
	int ret = 0;

	mutex_lock(&tui->lock);
	if (tui->closed) {
		ret = -ESHUTDOWN;
	} else if (!tui->pending || tui->acknowledged || response->id != tui->command ||
		   response->return_code > 2) {
		ret = -EINVAL;
	} else {
		tui->response = *response;
		tui->acknowledged = true;
		complete(&tui->response_ready);
	}
	mutex_unlock(&tui->lock);
	return ret;
}

static u32 mitee_tui_request(struct mitee_tui *tui, u32 command,
			     struct mitee_tui_response *response)
{
	unsigned long completed;
	u32 ret;

	mutex_lock(&tui->lock);
	if (tui->closed || !tui->clients) {
		mutex_unlock(&tui->lock);
		return MITEE_TUI_INTERNAL;
	}
	memset(&tui->response, 0, sizeof(tui->response));
	reinit_completion(&tui->response_ready);
	tui->command = command;
	tui->pending = true;
	tui->acknowledged = false;
	tui->event_active = true;
	wake_up_all(&tui->event);
	mutex_unlock(&tui->lock);

	completed = wait_for_completion_timeout(&tui->response_ready,
						msecs_to_jiffies(5000));
	mutex_lock(&tui->lock);
	if (tui->closed || !tui->clients) {
		ret = MITEE_TUI_INTERNAL;
	} else if (!completed) {
		/* The ABI has no sequence number: forbid a late ACK of a later command. */
		WRITE_ONCE(tui->closed, true);
		ret = MITEE_TUI_TIMEOUT;
		wake_up_all(&tui->event);
	} else if (!tui->acknowledged) {
		ret = MITEE_TUI_INTERNAL;
	} else {
		*response = tui->response;
		ret = response->return_code == 0 ? MITEE_TUI_OK :
		      response->return_code == 1 ? MITEE_TUI_INTERNAL : MITEE_TUI_UNKNOWN;
	}
	tui->command = 0;
	tui->pending = false;
	tui->event_active = false;
	mutex_unlock(&tui->lock);
	return ret;
}

static void mitee_tui_font_release(struct mitee_tui *tui)
{
	if (tui->font) {
		mitee_tui_shm_retire(tui->pool, tui->font);
		mitee_tui_shm_put(tui->font);
		tui->font = NULL;
		tui->font_size = 0;
	}
}

static u32 mitee_tui_font(struct mitee_tui *tui, struct optee_msg_param_value *value,
			  void *buffer, u32 capacity, u32 *size_out)
{
	struct mitee_tui_response response;
	u64 offset = value->c, count = value->b;
	u32 ret;

	if (!count || count > capacity)
		return MITEE_TUI_BAD_PARAMETERS;
	if (!offset) {
		mitee_tui_font_release(tui);
		ret = mitee_tui_request(tui, MITEE_TUI_GET_FONT, &response);
		if (ret)
			return ret;
		tui->font = mitee_tui_shm_get(tui->pool, response.data.font.id);
		if (!tui->font)
			return MITEE_TUI_BAD_PARAMETERS;
		tui->font_size = response.data.font.size;
		if (!tui->font_size || tui->font_size > tui->font->size) {
			mitee_tui_font_release(tui);
			return MITEE_TUI_BAD_PARAMETERS;
		}
	}
	if (!tui->font || offset >= tui->font_size)
		return MITEE_TUI_BAD_PARAMETERS;
	count = min_t(u64, count, tui->font_size - offset);
	memcpy(buffer, (u8 *)tui->font->buffer + offset, count);
	value->b = offset ? count : tui->font_size;
	*size_out = count;
	if (count == tui->font_size - offset)
		mitee_tui_font_release(tui);
	return MITEE_TUI_OK;
}

u32 mitee_tui_rpc(void *data, struct optee_msg_param_value *value,
		  void *buffer, u32 size, u32 *size_out)
{
	struct mitee_tui *tui = data;
	struct mitee_tui_response response;
	struct mitee_tui_screen screen = {};
	u32 command, ret;

	if (!tui || !value || !size_out)
		return MITEE_TUI_BAD_PARAMETERS;
	*size_out = 0;
	command = value->a; /* Stock dispatch reads only the low u32. */
	mutex_lock(&tui->call_lock);
	if (READ_ONCE(tui->closed)) {
		ret = MITEE_TUI_INTERNAL;
		goto out;
	}
	switch (command) {
	case 0:
		ret = U32_MAX; /* Stock NONE returns -1. */
		break;
	case MITEE_TUI_GET_SCREEN:
		if (!buffer || size < sizeof(screen)) {
			ret = MITEE_TUI_BAD_PARAMETERS;
			break;
		}
		ret = mitee_tui_request(tui, command, &response);
		if (!ret) {
			screen.width = response.data.resolution.width;
			screen.height = response.data.resolution.height;
			/* Stock only writes width/height; keep other output bytes zero. */
			memcpy(buffer, &screen, sizeof(screen));
			*size_out = sizeof(screen);
		}
		break;
	case MITEE_TUI_OPEN:
	case MITEE_TUI_CLOSE:
		ret = mitee_tui_request(tui, command, &response);
		if (!ret && command == MITEE_TUI_CLOSE) {
			value->a = 0;
			mitee_tui_font_release(tui);
		}
		break;
	case MITEE_TUI_GET_FONT:
		ret = buffer ? mitee_tui_font(tui, value, buffer, size, size_out) :
			      MITEE_TUI_BAD_PARAMETERS;
		break;
	default:
		ret = MITEE_TUI_UNKNOWN;
		break;
	}
out:
	mutex_unlock(&tui->call_lock);
	return ret;
}

void mitee_tui_cancel(struct mitee_tui *tui)
{
	mutex_lock(&tui->lock);
	WRITE_ONCE(tui->closed, true);
	complete_all(&tui->response_ready);
	wake_up_all(&tui->event);
	mutex_unlock(&tui->lock);
}

void mitee_tui_close(struct mitee_tui *tui)
{
	mitee_tui_cancel(tui);
	mutex_lock(&tui->call_lock);
	mitee_tui_font_release(tui);
	mutex_unlock(&tui->call_lock);
}
