// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi's client-only SHM_ALLOC "mem" extension, stock tee_ioctl 0x9650. */
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include "mitee_tee.h"
#include "../tee_private.h"

#define MITEE_SHM_ALLOC_MEM 0x006d656dU
#define MITEE_SHM_VMALLOC_FLAGS 0x14aU

static long mitee_client_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);
	struct tee_ioctl_shm_alloc_data __user *udata = (void __user *)arg;
	struct tee_ioctl_shm_alloc_data data;
	struct tee_shm *shm;
	long ret;

	if (cmd != TEE_IOC_SHM_ALLOC)
		return tee->client_fops->unlocked_ioctl(file, cmd, arg);
	if (copy_from_user(&data, udata, sizeof(data)))
		return -EFAULT;
	if (data.flags != MITEE_SHM_ALLOC_MEM)
		return tee->client_fops->unlocked_ioctl(file, cmd, arg);
	shm = mitee_memory_alloc_owned(ctx, data.size);
	if (IS_ERR(shm)) {
		ret = PTR_ERR(shm);
		goto log;
	}
	data.size = tee_shm_get_size(shm);
	data.id = tee_shm_get_id(shm);
	/* These are stock userspace ABI bits, not Linux 6.6's internal flags. */
	data.flags = MITEE_SHM_VMALLOC_FLAGS;
	if (copy_to_user(udata, &data, sizeof(data)))
		ret = -EFAULT;
	else
		ret = tee_shm_get_fd(shm);
	/* Failed copy/fd allocation follows the same unregister/reclaim path as
	 * fd/VMA close. Never free backing before the guest relinquishes it.
	 */
	tee_shm_put(shm);
log:
	dev_dbg(tee->dev, "client SHM_ALLOC mem size=%llu status=%ld\n", data.size, ret);
	return ret;
}

static int mitee_client_file_open(struct inode *inode, struct file *file)
{
	struct tee_device *dev = container_of(inode->i_cdev, struct tee_device, cdev);
	struct mitee_tee *tee = tee_get_drvdata(dev);

	return tee->client_fops->open(inode, file);
}

static int mitee_client_file_release(struct inode *inode, struct file *file)
{
	struct tee_context *ctx = file->private_data;
	struct mitee_tee *tee = tee_get_drvdata(ctx->teedev);

	return tee->client_fops->release(inode, file);
}

static const struct file_operations mitee_client_fops = {
	.owner = THIS_MODULE,
	.open = mitee_client_file_open,
	.release = mitee_client_file_release,
	.unlocked_ioctl = mitee_client_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

int mitee_client_device_init(struct mitee_tee *tee)
{
	const struct file_operations *ops = tee->client->cdev.ops;

	if (!ops || !ops->open || !ops->release || !ops->unlocked_ioctl)
		return -EINVAL;
	/* The extension is installed only on this unpublished MiTEE client.
	 * Generic TEE devices and the supplicant keep rejecting unknown flags.
	 */
	tee->client_fops = ops;
	tee->client->cdev.ops = &mitee_client_fops;
	return 0;
}
