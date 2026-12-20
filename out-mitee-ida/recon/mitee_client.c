// SPDX-License-Identifier: GPL-2.0-only
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/tee_core.h>
#include <linux/uaccess.h>
#include <linux/uuid.h>
#include "mitee_client.h"
#include "mitee_tee_shm_compat.h"
#include "mitee_core.h"
#include "mitee_memory.h"
#include "mitee_params.h"
#include "mitee_tee.h"

#define MITEE_CLIENT_SHM_MAGIC	0x6d656dU
#define MITEE_CLIENT_SHM_FLAGS	0x14aU

extern int mitee_memory_register(struct tee_context *ctx, struct tee_shm *shm,
				 struct page **pages, size_t num_pages,
				 unsigned long start);
extern int mitee_memory_unregister(struct tee_context *ctx,
				   struct tee_shm *shm);


static int mitee_client_close_session_msg(struct mitee_tee *tee, u32 session)
{
	struct mitee_core_msg msg = {};

	msg.cmd = 2;
	msg.session = session;
	return mitee_tasks_call(&tee->tasks, &msg, 0x20);
}

static const struct file_operations mitee_client_fops = {
	.owner = THIS_MODULE,
	.open = mitee_client_file_open,
	.release = mitee_client_file_release,
	.unlocked_ioctl = mitee_client_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

int mitee_buffer_resolve(void *data, u64 id, u64 addr, u64 size, u64 attr,
			 struct mitee_rpc_span *span)
{
	struct mitee_tee *tee = data;
	struct tee_shm *shm;
	void *va;
	u64 offs;

	(void)attr;
	shm = mitee_memory_get(&tee->memory, id, false);
	if (!shm || IS_ERR(shm))
		return -EINVAL;
	if (addr < shm->paddr)
		goto err_put;
	offs = addr - shm->paddr;
	if (offs > shm->size || size > shm->size - offs)
		goto err_put;
	va = tee_shm_get_va(shm, offs);
	if (IS_ERR(va))
		goto err_put;
	span->buffer = va;
	span->capacity = size;
	span->pin = shm;
	return 0;

err_put:
	tee_shm_put(shm);
	return -EINVAL;
}

void mitee_buffer_release(void *data, struct mitee_rpc_span *span)
{
	(void)data;
	if (!span || !span->pin)
		return;
	tee_shm_put(span->pin);
	span->capacity = 0;
	span->pin = NULL;
	span->buffer = NULL;
}

int mitee_client_open(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data;

	if (!tee->published)
		return -ESHUTDOWN;
	data = kmalloc(sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	mutex_init(&data->lock);
	INIT_LIST_HEAD(&data->sessions);
	INIT_LIST_HEAD(&data->pending);
	ctx->data = data;
	ctx->cap_memref_null = true;
	return 0;
}

void mitee_client_release(struct tee_context *ctx)
{
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct mitee_context *data = ctx->data;
	struct mitee_session *sess, *tmp;

	if (!data)
		return;
	list_for_each_entry_safe(sess, tmp, &data->sessions, link) {
		if (tee->published)
			mitee_client_close_session_msg(tee, sess->id);
		list_del(&sess->link);
		kfree(sess);
	}
	kfree(data);
	ctx->data = NULL;
}

int mitee_client_device_init(struct mitee_tee *tee)
{
	struct tee_device *teedev = tee->client;
	const struct file_operations *fops = teedev->cdev.ops;

	if (!fops || !fops->open || !fops->release || !fops->unlocked_ioctl)
		return -EINVAL;
	tee->client_fops = (void *)fops;
	teedev->cdev.ops = &mitee_client_fops;
	return 0;
}

int mitee_client_file_open(struct inode *inode, struct file *file)
{
	struct tee_device *teedev =
		container_of(inode->i_cdev, struct tee_device, cdev);
	struct mitee_tee *tee = tee_get_drvdata(teedev);
	const struct file_operations *fops = tee->client_fops;

	return fops->open(inode, file);
}

int mitee_client_file_release(struct inode *inode, struct file *file)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	const struct file_operations *fops = tee->client_fops;

	return fops->release(inode, file);
}

long mitee_client_ioctl(struct file *file, unsigned int cmd,
			unsigned long arg)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	const struct file_operations *fops = tee->client_fops;
	struct tee_ioctl_shm_alloc_data data;
	struct tee_shm *shm;
	int fd;

	if (cmd != TEE_IOC_SHM_ALLOC)
		return fops->unlocked_ioctl(file, cmd, arg);
	if (copy_from_user(&data, (void __user *)arg, sizeof(data)))
		return -EFAULT;
	if (data.flags != MITEE_CLIENT_SHM_MAGIC)
		return fops->unlocked_ioctl(file, cmd, arg);
	shm = mitee_memory_alloc_owned(ctx, data.size);
	if (IS_ERR(shm))
		return PTR_ERR(shm);
	data.size = shm->size;
	data.flags = MITEE_CLIENT_SHM_FLAGS;
	data.id = shm->id;
	if (copy_to_user((void __user *)arg, &data, sizeof(data))) {
		tee_shm_put(shm);
		return -EFAULT;
	}
	fd = mitee_tee_shm_get_fd(shm);
	tee_shm_put(shm);
	return fd;
}

const struct tee_driver_ops mitee_client_ops = {
	.get_version = mitee_get_version,
	.open = mitee_client_open,
	.release = mitee_client_release,
	.open_session = mitee_open_session,
	.close_session = mitee_close_session,
	.invoke_func = mitee_invoke,
	.cancel_req = mitee_cancel,
	.shm_register = mitee_memory_register,
	.shm_unregister = mitee_memory_unregister,
};

const struct tee_desc mitee_client_desc = {
	.name = "mitee-clnt",
	.ops = &mitee_client_ops,
	.owner = THIS_MODULE,
};

