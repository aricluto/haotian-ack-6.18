// SPDX-License-Identifier: GPL-2.0
#define pr_fmt(fmt) "miev: " fmt

#include <miev/mievent.h>
#include <linux/ktime.h>
#include <linux/seq_buf.h>
#include "midevice.h"

struct misight_mievent *cdev_tevent_alloc(unsigned int eventid)
{
	struct misight_mievent *event;
	char **buf_ptr = miev_get_work_msg();
	int length;

	if (!buf_ptr)
		return NULL;
	event = (struct misight_mievent *)*buf_ptr;
	event->eventid = eventid;
	event->time = ktime_get_real_seconds();
	event->buf_ptr = buf_ptr;
	length = snprintf(*buf_ptr + sizeof(*event),
			  MIEV_MAX_EVENT_SIZE - sizeof(*event),
			  "EventId %d -t %lld -paraList {", eventid, event->time);
	if (length <= 0 || length >= MIEV_MAX_EVENT_SIZE - sizeof(*event)) {
		miev_release_work_msg(buf_ptr);
		return NULL;
	}
	event->used_size = sizeof(*event) + length;
	return event;
}
EXPORT_SYMBOL_GPL(cdev_tevent_alloc);

static void miev_quote(struct seq_buf *seq, const char *value)
{
	const unsigned char *p = (const unsigned char *)value;

	seq_buf_printf(seq, "\"");
	for (; *p && !seq_buf_has_overflowed(seq); p++) {
		if (*p == '"' || *p == '\\')
			seq_buf_printf(seq, "\\%c", *p);
		else if (*p < 0x20)
			seq_buf_printf(seq, "\\u%04x", *p);
		else
			seq_buf_printf(seq, "%c", *p);
	}
	seq_buf_printf(seq, "\"");
}

static int miev_add_payload(struct misight_mievent *event, const char *key,
			    const char *value, int type)
{
	char *buffer = miev_event_buffer(event);
	struct seq_buf seq;

	if (!buffer || !key || !value)
		return -EINVAL;
	if (strnlen(key, MIEV_MAX_EVENT_SIZE + 1) > MIEV_MAX_EVENT_SIZE ||
	    strnlen(value, MIEV_MAX_EVENT_SIZE + 1) > MIEV_MAX_EVENT_SIZE)
		return -EMSGSIZE;
	if (event->used_size < sizeof(*event) ||
	    event->used_size >= MIEV_MAX_EVENT_SIZE)
		return -EINVAL;
	seq_buf_init(&seq, buffer + event->used_size,
		     MIEV_MAX_EVENT_SIZE - event->used_size);
	if (event->para_cnt)
		seq_buf_printf(&seq, ",");
	miev_quote(&seq, key);
	seq_buf_printf(&seq, ":");
	if (type == STR_T)
		miev_quote(&seq, value);
	else
		seq_buf_printf(&seq, "%s", value);
	/* Keep space for the closing brace and NUL; failed appends are discarded. */
	if (seq_buf_has_overflowed(&seq) ||
	    seq_buf_used(&seq) + 2 > MIEV_MAX_EVENT_SIZE - event->used_size) {
		buffer[event->used_size] = '\0';
		return -EMSGSIZE;
	}
	event->used_size += seq_buf_used(&seq);
	event->para_cnt++;
	return 0;
}

int cdev_tevent_add_int(struct misight_mievent *event, const char *key,
			long value)
{
	char number[32];

	snprintf(number, sizeof(number), "%ld", value);
	return miev_add_payload(event, key, number, INT_T);
}
EXPORT_SYMBOL_GPL(cdev_tevent_add_int);

int cdev_tevent_add_str(struct misight_mievent *event, const char *key,
			const char *value)
{
	return miev_add_payload(event, key, value, STR_T);
}
EXPORT_SYMBOL_GPL(cdev_tevent_add_str);

int cdev_tevent_write(struct misight_mievent *event)
{
	char *buffer = miev_event_buffer(event);
	int ret;

	if (!buffer || !event->para_cnt ||
	    event->used_size < sizeof(*event) ||
	    event->used_size + 1 >= MIEV_MAX_EVENT_SIZE)
		return -EINVAL;
	buffer[event->used_size++] = '}';
	buffer[event->used_size] = '\0';
	ret = write_kbuf(event->buf_ptr, sizeof(*event),
			 event->used_size - sizeof(*event));
	if (ret)
		buffer[--event->used_size] = '\0';
	return ret;
}
EXPORT_SYMBOL_GPL(cdev_tevent_write);

void cdev_tevent_destroy(struct misight_mievent *event)
{
	if (event)
		miev_release_work_msg(event->buf_ptr);
}
EXPORT_SYMBOL_GPL(cdev_tevent_destroy);
