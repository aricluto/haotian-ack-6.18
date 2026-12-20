// SPDX-License-Identifier: GPL-2.0-only
/* Stock optee_rpc_cmd 0x7394/0x7584 and wq_entry_get 0x77e8. */
#include <linux/completion.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include "mitee_rpc_dispatch.h"

struct mitee_rpc_wait_entry {
	struct list_head link;
	struct completion done;
	u32 key;
	bool sleeping;
};

void mitee_rpc_waitqueue_init(struct mitee_rpc_waitqueue *queue)
{
	mutex_init(&queue->lock);
	INIT_LIST_HEAD(&queue->entries);
	init_waitqueue_head(&queue->drain);
	queue->sleepers = 0;
	queue->closed = false;
}

static struct mitee_rpc_wait_entry *
mitee_rpc_wait_entry_get(struct mitee_rpc_waitqueue *queue, u32 key)
{
	struct mitee_rpc_wait_entry *entry;

	list_for_each_entry(entry, &queue->entries, link)
		if (entry->key == key)
			return entry;
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return NULL;
	init_completion(&entry->done);
	entry->key = key;
	list_add_tail(&entry->link, &queue->entries);
	return entry;
}

int mitee_rpc_waitqueue_call(struct mitee_rpc_waitqueue *queue, u32 key,
			     bool wake, u32 *result)
{
	struct mitee_rpc_wait_entry *entry;
	int ret = 0;

	mutex_lock(&queue->lock);
	if (queue->closed) {
		ret = -ESHUTDOWN;
		goto out;
	}
	entry = mitee_rpc_wait_entry_get(queue, key);
	if (!entry) {
		*result = MITEE_RPC_OUT_OF_MEMORY;
		goto out;
	}
	*result = MITEE_RPC_SUCCESS;
	if (wake) {
		complete(&entry->done);
		goto out;
	}
	/* Stock frees after one sleep; two sleepers would share freed memory. */
	if (entry->sleeping) {
		*result = MITEE_RPC_BUSY;
		goto out;
	}
	entry->sleeping = true;
	queue->sleepers++;
	mutex_unlock(&queue->lock);

	wait_for_completion(&entry->done);

	mutex_lock(&queue->lock);
	if (queue->closed)
		ret = -ESHUTDOWN;
	list_del(&entry->link);
	kfree(entry);
	queue->sleepers--;
	wake_up_all(&queue->drain);
out:
	mutex_unlock(&queue->lock);
	return ret;
}

void mitee_rpc_waitqueue_cancel(struct mitee_rpc_waitqueue *queue)
{
	struct mitee_rpc_wait_entry *entry;

	mutex_lock(&queue->lock);
	queue->closed = true;
	list_for_each_entry(entry, &queue->entries, link)
		complete_all(&entry->done);
	mutex_unlock(&queue->lock);
}

void mitee_rpc_waitqueue_close(struct mitee_rpc_waitqueue *queue)
{
	struct mitee_rpc_wait_entry *entry, *next;

	mitee_rpc_waitqueue_cancel(queue);
	wait_event(queue->drain, !READ_ONCE(queue->sleepers));
	mutex_lock(&queue->lock);
	list_for_each_entry_safe(entry, next, &queue->entries, link) {
		list_del(&entry->link);
		kfree(entry);
	}
	mutex_unlock(&queue->lock);
}
