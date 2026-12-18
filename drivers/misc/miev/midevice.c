// SPDX-License-Identifier: GPL-2.0
#define pr_fmt(fmt) "miev: " fmt

#include "midevice.h"
#include <miev/mievent.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>
#include <linux/preempt.h>

#define FIFO_SIZE (64 * 1024)
static struct miev_device *miev_dev;
static char *record_buffer;
static bool miev_ready;

/* All FIFO operations, including eviction, are serialized by dev->lock. */
static int miev_record_size(void)
{
	int size;

	if (kfifo_out_peek(&miev_dev->fifo, &size, sizeof(size)) != sizeof(size) ||
	    size <= 0 || size > MIEV_MAX_EVENT_SIZE ||
	    kfifo_len(&miev_dev->fifo) < sizeof(size) + size)
		return -EIO;
	return size;
}

static int miev_write_record(char *kbuf, int size)
{
	unsigned int copied;
	int oldest, ret;

	if (!kbuf || size <= 0)
		return -EINVAL;
	if (size > MIEV_MAX_EVENT_SIZE)
		return -EMSGSIZE;
	mutex_lock(&miev_dev->lock);
	while (kfifo_avail(&miev_dev->fifo) < size + sizeof(size)) {
		oldest = miev_record_size();
		if (oldest < 0) {
			kfifo_reset(&miev_dev->fifo);
			break;
		}
		copied = kfifo_out(&miev_dev->fifo, record_buffer,
				   sizeof(oldest) + oldest);
		if (copied != sizeof(oldest) + oldest) {
			kfifo_reset(&miev_dev->fifo);
			break;
		}
	}
	copied = kfifo_in(&miev_dev->fifo, &size, sizeof(size));
	ret = copied == sizeof(size) ? kfifo_in(&miev_dev->fifo, kbuf, size) : -EIO;
	if (ret != size) {
		kfifo_reset(&miev_dev->fifo);
		ret = -EIO;
	}
	mutex_unlock(&miev_dev->lock);
	if (ret > 0)
		wake_up_interruptible(&miev_dev->wait_queue);
	return ret;
}

#define MIEV_POOL_SIZE 10

struct miev_work_struct {
	bool used;
	bool queued;
	bool submitted;
	int size;
	int offset;
	char *buffer;
	struct work_struct work;
};

static struct miev_work_struct miev_works[MIEV_POOL_SIZE];
static struct workqueue_struct *miev_workqueue;
static DEFINE_SPINLOCK(miev_pool_lock);
static unsigned int next_slot;

static struct miev_work_struct *miev_find_slot(char **buf_ptr)
{
	for (int i = 0; i < MIEV_POOL_SIZE; i++) {
		if (buf_ptr == &miev_works[i].buffer)
			return &miev_works[i];
	}
	return NULL;
}

char **miev_get_work_msg(void)
{
	struct miev_work_struct *slot = NULL;
	unsigned long flags;

	if (!READ_ONCE(miev_ready))
		return NULL;
	spin_lock_irqsave(&miev_pool_lock, flags);
	for (int i = 0; i < MIEV_POOL_SIZE; i++) {
		unsigned int index = (next_slot + i) % MIEV_POOL_SIZE;

		if (miev_works[index].used || miev_works[index].queued)
			continue;
		slot = &miev_works[index];
		slot->used = true;
		slot->submitted = false;
		next_slot = (index + 1) % MIEV_POOL_SIZE;
		break;
	}
	spin_unlock_irqrestore(&miev_pool_lock, flags);
	if (!slot)
		return NULL;
	memset(slot->buffer, 0, MIEV_MAX_EVENT_SIZE);
	return &slot->buffer;
}

void miev_release_work_msg(char **buf_ptr)
{
	struct miev_work_struct *slot = miev_find_slot(buf_ptr);
	unsigned long flags;

	if (!slot)
		return;
	spin_lock_irqsave(&miev_pool_lock, flags);
	slot->used = false;
	/* queued remains set until the worker finishes using the buffer. */
	spin_unlock_irqrestore(&miev_pool_lock, flags);
}

char *miev_event_buffer(struct misight_mievent *event)
{
	char *buffer = NULL;
	unsigned long flags;

	if (!event || !READ_ONCE(miev_ready))
		return NULL;
	spin_lock_irqsave(&miev_pool_lock, flags);
	for (int i = 0; i < MIEV_POOL_SIZE; i++) {
		struct miev_work_struct *slot = &miev_works[i];

		if ((void *)event == slot->buffer && slot->used &&
		    !slot->submitted && event->buf_ptr == &slot->buffer) {
			buffer = slot->buffer;
			break;
		}
	}
	spin_unlock_irqrestore(&miev_pool_lock, flags);
	return buffer;
}

static void do_miev_work(struct work_struct *work)
{
	struct miev_work_struct *slot =
		container_of(work, struct miev_work_struct, work);
	unsigned long flags;
	int ret;

	ret = miev_write_record(slot->buffer + slot->offset, slot->size);
	if (ret < 0)
		pr_err_ratelimited("deferred event write failed: %d\n", ret);
	spin_lock_irqsave(&miev_pool_lock, flags);
	slot->queued = false;
	spin_unlock_irqrestore(&miev_pool_lock, flags);
}

int write_kbuf(char **buf_ptr, int offset, int size)
{
	struct miev_work_struct *slot = miev_find_slot(buf_ptr);
	unsigned long flags;
	int ret;
	/* Capture the caller context before taking the pool spinlock. */
	bool deferred = !preemptible();

	if (!READ_ONCE(miev_ready))
		return -ENODEV;
	if (!slot || offset < 0 || size <= 0 ||
	    offset >= MIEV_MAX_EVENT_SIZE || size > MIEV_MAX_EVENT_SIZE - offset)
		return -EINVAL;
	spin_lock_irqsave(&miev_pool_lock, flags);
	if (!slot->used || slot->submitted) {
		spin_unlock_irqrestore(&miev_pool_lock, flags);
		return -EINVAL;
	}
	slot->submitted = true;
	slot->queued = true;
	slot->offset = offset;
	slot->size = size;
	if (deferred) {
		if (!queue_work(miev_workqueue, &slot->work)) {
			slot->queued = false;
			slot->submitted = false;
			spin_unlock_irqrestore(&miev_pool_lock, flags);
			return -EBUSY;
		}
		spin_unlock_irqrestore(&miev_pool_lock, flags);
		return 0;
	}
	spin_unlock_irqrestore(&miev_pool_lock, flags);
	ret = miev_write_record(slot->buffer + offset, size);
	spin_lock_irqsave(&miev_pool_lock, flags);
	slot->queued = false;
	if (ret < 0)
		slot->submitted = false;
	spin_unlock_irqrestore(&miev_pool_lock, flags);
	return ret < 0 ? ret : 0;
}

static void miev_free_pool(void)
{
	if (miev_workqueue) {
		destroy_workqueue(miev_workqueue);
		miev_workqueue = NULL;
	}
	for (int i = 0; i < MIEV_POOL_SIZE; i++) {
		kfree(miev_works[i].buffer);
		miev_works[i].buffer = NULL;
	}
}

static int miev_init_pool(void)
{
	miev_workqueue = alloc_ordered_workqueue("miev_workqueue", WQ_MEM_RECLAIM);
	if (!miev_workqueue)
		return -ENOMEM;
	for (int i = 0; i < MIEV_POOL_SIZE; i++) {
		miev_works[i].buffer = kmalloc(MIEV_MAX_EVENT_SIZE, GFP_KERNEL);
		if (!miev_works[i].buffer) {
			miev_free_pool();
			return -ENOMEM;
		}
		INIT_WORK(&miev_works[i].work, do_miev_work);
	}
	return 0;
}

static long miev_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	if (_IOC_TYPE(cmd) != MIEV_IOC_MAGIC || _IOC_NR(cmd) > MIEV_IOC_MAXNR)
		return -EINVAL;
	if (!access_ok((void __user *)arg, _IOC_SIZE(cmd)))
		return -EFAULT;
	switch (cmd) {
	case MIEV_IOC_WRITE:
	case MIEV_IOC_READ:
	case MIEV_IOC_NONE:
		return 0;
	default:
		return -ENOTTY;
	}
}

static __poll_t miev_poll(struct file *filp, poll_table *wait)
{
	__poll_t mask = 0;

	poll_wait(filp, &miev_dev->wait_queue, wait);
	mutex_lock(&miev_dev->lock);
	if (!kfifo_is_empty(&miev_dev->fifo))
		mask = EPOLLIN | EPOLLRDNORM;
	mutex_unlock(&miev_dev->lock);
	return mask;
}

static ssize_t miev_read(struct file *filp, char __user *ubuf, size_t size,
			 loff_t *offset)
{
	int length, ret = 0;
	unsigned int copied;

	if (!size)
		return 0;
	mutex_lock(&miev_dev->lock);
	if (kfifo_is_empty(&miev_dev->fifo))
		goto out;
	length = miev_record_size();
	if (length < 0) {
		kfifo_reset(&miev_dev->fifo);
		ret = length;
		goto out;
	}
	/* Keep the whole record queued on a short buffer or failed user copy. */
	if (size < length) {
		ret = -EMSGSIZE;
		goto out;
	}
	copied = kfifo_out_peek(&miev_dev->fifo, record_buffer,
				sizeof(length) + length);
	if (copied != sizeof(length) + length) {
		ret = -EIO;
		goto out;
	}
	if (copy_to_user(ubuf, record_buffer + sizeof(length), length)) {
		ret = -EFAULT;
		goto out;
	}
	copied = kfifo_out(&miev_dev->fifo, record_buffer,
			   sizeof(length) + length);
	ret = copied == sizeof(length) + length ? length : -EIO;
out:
	mutex_unlock(&miev_dev->lock);
	return ret;
}

static ssize_t miev_write(struct file *filp, const char __user *ubuf,
			  size_t size, loff_t *offset)
{
	char *buffer;
	int ret;

	if (!size)
		return 0;
	size = min_t(size_t, size, MIEV_MAX_EVENT_SIZE);
	buffer = memdup_user(ubuf, size);
	if (IS_ERR(buffer))
		return PTR_ERR(buffer);
	ret = miev_write_record(buffer, size);
	kfree(buffer);
	return ret;
}

static int miev_open(struct inode *inode, struct file *filp)
{
	return READ_ONCE(miev_ready) ? 0 : -ENODEV;
}

static const struct file_operations miev_fops = {
	.open = miev_open,
	.owner = THIS_MODULE,
	.read = miev_read,
	.write = miev_write,
	.unlocked_ioctl = miev_ioctl,
	.poll = miev_poll,
};

static int __init miev_init_module(void)
{
	struct device *device;
	int ret;

	miev_dev = kzalloc(sizeof(*miev_dev), GFP_KERNEL);
	if (!miev_dev)
		return -ENOMEM;
	mutex_init(&miev_dev->lock);
	init_waitqueue_head(&miev_dev->wait_queue);
	record_buffer = kmalloc(MIEV_MAX_EVENT_SIZE + sizeof(int), GFP_KERNEL);
	if (!record_buffer) {
		ret = -ENOMEM;
		goto err_dev;
	}
	ret = kfifo_alloc(&miev_dev->fifo, FIFO_SIZE, GFP_KERNEL);
	if (ret)
		goto err_buffer;
	ret = miev_init_pool();
	if (ret)
		goto err_fifo;
	miev_dev->dev_no = MKDEV(DEV_MAJOR, DEV_MINOR);
	ret = register_chrdev_region(miev_dev->dev_no, 1, DEV_NAME);
	if (ret)
		ret = alloc_chrdev_region(&miev_dev->dev_no, 0, 1, DEV_NAME);
	if (ret)
		goto err_pool;
	miev_dev->my_class = class_create(DEV_NAME);
	if (IS_ERR(miev_dev->my_class)) {
		ret = PTR_ERR(miev_dev->my_class);
		goto err_region;
	}
	cdev_init(&miev_dev->chrdev, &miev_fops);
	miev_dev->chrdev.owner = THIS_MODULE;
	/* Initialize all state before publishing a callable character device. */
	ret = cdev_add(&miev_dev->chrdev, miev_dev->dev_no, 1);
	if (ret)
		goto err_class;
	device = device_create(miev_dev->my_class, NULL, miev_dev->dev_no,
			       NULL, DEV_NAME);
	if (IS_ERR(device)) {
		ret = PTR_ERR(device);
		goto err_cdev;
	}
	WRITE_ONCE(miev_ready, true);
	return 0;
err_cdev:
	cdev_del(&miev_dev->chrdev);
err_class:
	WRITE_ONCE(miev_ready, false);
	class_destroy(miev_dev->my_class);
err_region:
	unregister_chrdev_region(miev_dev->dev_no, 1);
err_pool:
	miev_free_pool();
err_fifo:
	kfifo_free(&miev_dev->fifo);
err_buffer:
	kfree(record_buffer);
err_dev:
	kfree(miev_dev);
	miev_dev = NULL;
	return ret;
}

static void __exit miev_exit_module(void)
{
	WRITE_ONCE(miev_ready, false);
	device_destroy(miev_dev->my_class, miev_dev->dev_no);
	cdev_del(&miev_dev->chrdev);
	class_destroy(miev_dev->my_class);
	unregister_chrdev_region(miev_dev->dev_no, 1);
	miev_free_pool();
	kfifo_free(&miev_dev->fifo);
	kfree(record_buffer);
	kfree(miev_dev);
}

module_init(miev_init_module);
module_exit(miev_exit_module);
MODULE_AUTHOR("huangqibo <huangqibo@xiaomi.com>");
MODULE_DESCRIPTION("exception log transfer.");
MODULE_LICENSE("GPL");
