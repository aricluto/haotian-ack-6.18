// SPDX-License-Identifier: GPL-2.0-only
/* Haotian TUI poll/ioctl ABI with pinned device, fd and font lifetimes. */
#include <linux/anon_inodes.h>
#include <linux/cdev.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include "mitee_tui_device.h"

struct mitee_tui_endpoint {
	struct cdev cdev;
	struct device dev;
	struct class *class;
	struct mitee_tui_device *context;
};

struct mitee_tui_device {
	struct kref refs;
	struct mutex io_lock; /* Ioctl notification, SHM and backend detach. */
	struct mutex register_lock; /* Registry changes; never held by ACK. */
	struct mitee_tui tui;
	struct mitee_tui_shm_pool pool;
	struct mitee_msgq_owner *owner;
	struct mitee_rpc_dispatch *rpc;
	struct mitee_tui_endpoint *endpoints[2];
	u32 token;
	bool published;
	bool connected;
	bool registered;
	bool detached;
};

static void mitee_tui_device_release(struct kref *ref)
{
	struct mitee_tui_device *device = container_of(ref, struct mitee_tui_device, refs);

	kfree(device);
}

static void mitee_tui_endpoint_release(struct device *dev)
{
	struct mitee_tui_endpoint *endpoint = container_of(dev, struct mitee_tui_endpoint, dev);

	kref_put(&endpoint->context->refs, mitee_tui_device_release);
	kfree(endpoint);
}

static int mitee_tui_fd_release(struct inode *inode, struct file *file)
{
	mitee_tui_shm_put(file->private_data);
	return 0;
}

static int mitee_tui_fd_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct mitee_tui_shm *shm = file->private_data;

	if (!mitee_tui_shm_range(shm, vma->vm_pgoff, vma_pages(vma)))
		return -EINVAL;
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
	/* vm_file retains the fd reference until the last VMA is unmapped. */
	return remap_vmalloc_range(vma, shm->buffer, vma->vm_pgoff);
}

static const struct file_operations mitee_tui_fd_ops = {
	.owner = THIS_MODULE,
	.release = mitee_tui_fd_release,
	.mmap = mitee_tui_fd_mmap,
};

static int mitee_tui_alloc_ioctl(struct mitee_tui_device *device, void __user *user)
{
	struct mitee_tui_alloc data;
	struct mitee_tui_shm *shm;
	struct file *file;
	int fd, ret;

	if (copy_from_user(&data, user, sizeof(data)))
		return -EFAULT;
	if (data.flags || !data.name[0] || !memchr(data.name, 0, sizeof(data.name)))
		return -EINVAL;
	shm = mitee_tui_shm_alloc(&device->pool, data.size);
	if (IS_ERR(shm))
		return PTR_ERR(shm);
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		ret = fd;
		goto retire;
	}
	refcount_inc(&shm->refs);
	file = anon_inode_getfile((const char *)data.name, &mitee_tui_fd_ops, shm, O_RDWR);
	if (IS_ERR(file)) {
		ret = PTR_ERR(file);
		mitee_tui_shm_put(shm);
		goto unused;
	}
	data.flags = 1;
	data.id = shm->id;
	data.fd = fd;
	data.reserved = 0;
	if (copy_to_user(user, &data, sizeof(data))) {
		ret = -EFAULT;
		fput(file);
		goto unused;
	}
	fd_install(fd, file);
	mitee_tui_shm_put(shm);
	return 0;
unused:
	put_unused_fd(fd);
retire:
	mitee_tui_shm_retire(&device->pool, shm);
	mitee_tui_shm_put(shm);
	return ret;
}

static int mitee_tui_free_ioctl(struct mitee_tui_device *device, void __user *user)
{
	struct mitee_tui_alloc data;

	if (copy_from_user(&data, user, sizeof(data)))
		return -EFAULT;
	if (data.flags)
		return -EINVAL;
	/* Never close a caller's fd from a worker or free a still-mapped buffer. */
	return mitee_tui_shm_remove(&device->pool, data.id);
}

static int mitee_tui_ack_ioctl(struct mitee_tui_device *device, void __user *user)
{
	struct mitee_tui_ack_buffer ack;
	struct mitee_tui_response response = {};

	if (copy_from_user(&ack, user, sizeof(ack)))
		return -EFAULT;
	/* Stock accepts up to 40 bytes; require the header and zero absent fields. */
	if (ack.size < offsetof(struct mitee_tui_response, data) ||
	    ack.size > sizeof(response))
		return -EINVAL;
	if (copy_from_user(&response, u64_to_user_ptr(ack.pointer), ack.size))
		return -EFAULT;
	if (!response.return_code &&
	    ((response.id == MITEE_TUI_GET_SCREEN && ack.size < 16) ||
	     (response.id == MITEE_TUI_GET_FONT && ack.size < sizeof(response))))
		return -EINVAL;
	return mitee_tui_ack(&device->tui, &response);
}

static int mitee_tui_notify_cancel(struct mitee_tui_device *device)
{
	union mitee_call_args args = {};
	int ret;

	if (!device->connected) {
		args.words[0] = MITEE_CMD_NOTIFY;
		args.words[1] = 0x0a0b0c0dULL | (1ULL << 40);
		ret = mitee_msgq_owner_call(device->owner, &args);
		if (ret)
			return ret;
		device->token = args.words[0];
		if (!device->token || device->token == U32_MAX)
			return -EPROTO;
		device->connected = true;
	}
	memset(&args, 0, sizeof(args));
	args.words[0] = MITEE_CMD_NOTIFY;
	args.words[1] = device->token | (2ULL << 40) | (1ULL << 48);
	args.words[2] = 0x0c;
	/* Stock discards transport errors here; preserve them for userspace. */
	return mitee_msgq_owner_call(device->owner, &args);
}

static long mitee_tui_ioctl(struct file *file, unsigned int command, unsigned long arg)
{
	struct mitee_tui_endpoint *endpoint = file->private_data;
	struct mitee_tui_device *device = endpoint->context;
	struct mitee_tui_command request;
	void __user *user = (void __user *)arg;
	int ret;

	if (_IOC_TYPE(command) != 't')
		return -EINVAL;
	if (command == MITEE_TUI_IO_REGISTER) {
		/* Registry replacement drains a callback that may be waiting for ACK. */
		mutex_lock(&device->register_lock);
		mutex_lock(&device->io_lock);
		ret = device->detached || READ_ONCE(device->tui.closed) ? -ESHUTDOWN : 0;
		mutex_unlock(&device->io_lock);
		if (!ret) {
			ret = mitee_rpc_callback_register_context(device->rpc, 1, 3,
								  mitee_tui_rpc, &device->tui);
			if (!ret)
				device->registered = true;
		}
		mutex_unlock(&device->register_lock);
		return ret;
	}
	mutex_lock(&device->io_lock);
	if (device->detached || READ_ONCE(device->tui.closed)) {
		ret = -ESHUTDOWN;
		goto out;
	}
	switch (command) {
	case MITEE_TUI_IO_NOTIFY:
	case MITEE_TUI_IO_CLOSE:
		ret = 0; /* Both are no-ops in the haotian binary. */
		break;
	case MITEE_TUI_IO_WAITCMD:
		ret = mitee_tui_receive(&device->tui, &request);
		if (!ret && copy_to_user(user, &request, sizeof(request)))
			ret = -EFAULT;
		break;
	case MITEE_TUI_IO_ACK:
		ret = mitee_tui_ack_ioctl(device, user);
		break;
	case MITEE_TUI_IO_CANCEL:
		ret = mitee_tui_notify_cancel(device);
		break;
	case MITEE_TUI_IO_ALLOC:
		ret = mitee_tui_alloc_ioctl(device, user);
		break;
	case MITEE_TUI_IO_FREE:
		ret = mitee_tui_free_ioctl(device, user);
		break;
	default:
		ret = -ENOTTY;
		break;
	}
out:
	mutex_unlock(&device->io_lock);
	return ret;
}

static __poll_t mitee_tui_poll(struct file *file, poll_table *table)
{
	struct mitee_tui_endpoint *endpoint = file->private_data;
	struct mitee_tui *tui = &endpoint->context->tui;
	int event;

	poll_wait(file, &tui->event, table);
	event = mitee_tui_poll_event(tui);
	return event < 0 ? EPOLLERR | EPOLLHUP : event ? EPOLLIN | EPOLLRDNORM : 0;
}

static int mitee_tui_open(struct inode *inode, struct file *file)
{
	struct mitee_tui_endpoint *endpoint = container_of(inode->i_cdev,
							struct mitee_tui_endpoint, cdev);
	int ret;

	get_device(&endpoint->dev);
	/* Acquire the initialization made visible by publication of both endpoints. */
	ret = smp_load_acquire(&endpoint->context->published) ?
		mitee_tui_client_open(&endpoint->context->tui) : -EAGAIN;
	if (ret) {
		put_device(&endpoint->dev);
		return ret;
	}
	file->private_data = endpoint;
	return 0;
}

static int mitee_tui_release(struct inode *inode, struct file *file)
{
	struct mitee_tui_endpoint *endpoint = file->private_data;

	mitee_tui_client_release(&endpoint->context->tui);
	put_device(&endpoint->dev);
	return 0;
}

static const struct file_operations mitee_tui_ops = {
	.owner = THIS_MODULE,
	.open = mitee_tui_open,
	.release = mitee_tui_release,
	.poll = mitee_tui_poll,
	.unlocked_ioctl = mitee_tui_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ptr_ioctl,
#endif
};

static int mitee_tui_publish(struct mitee_tui_device *device, struct device *parent,
			     unsigned int index)
{
	const char *name = index ? "mitee-tui-supp" : "mitee-tui";
	const char *class_name = index ? "tui_supp_cls" : "tui_cls";
	struct mitee_tui_endpoint *endpoint;
	dev_t number;
	int ret;

	endpoint = kzalloc(sizeof(*endpoint), GFP_KERNEL);
	if (!endpoint)
		return -ENOMEM;
	endpoint->class = class_create(class_name);
	if (IS_ERR(endpoint->class)) {
		ret = PTR_ERR(endpoint->class);
		kfree(endpoint);
		return ret;
	}
	ret = alloc_chrdev_region(&number, 0, 1, name);
	if (ret)
		goto destroy_class;
	endpoint->context = device;
	kref_get(&device->refs);
	device_initialize(&endpoint->dev);
	endpoint->dev.release = mitee_tui_endpoint_release;
	endpoint->dev.class = endpoint->class;
	endpoint->dev.parent = parent;
	endpoint->dev.devt = number;
	ret = dev_set_name(&endpoint->dev, "%s", name);
	if (ret)
		goto put;
	cdev_init(&endpoint->cdev, &mitee_tui_ops);
	endpoint->cdev.owner = THIS_MODULE;
	ret = cdev_device_add(&endpoint->cdev, &endpoint->dev);
	if (ret)
		goto put;
	device->endpoints[index] = endpoint;
	return 0;
put:
	unregister_chrdev_region(number, 1);
	class_destroy(endpoint->class);
	put_device(&endpoint->dev);
	return ret;
destroy_class:
	class_destroy(endpoint->class);
	kfree(endpoint);
	return ret;
}

static void mitee_tui_unpublish(struct mitee_tui_device *device)
{
	struct mitee_tui_endpoint *endpoint;
	int index;

	for (index = 1; index >= 0; index--) {
		endpoint = device->endpoints[index];
		if (!endpoint)
			continue;
		cdev_device_del(&endpoint->cdev, &endpoint->dev);
		unregister_chrdev_region(endpoint->dev.devt, 1);
		class_destroy(endpoint->class);
		device->endpoints[index] = NULL;
		put_device(&endpoint->dev);
	}
}

struct mitee_tui_device *mitee_tui_device_create(struct device *parent,
						 struct mitee_msgq_owner *owner,
						 struct mitee_rpc_dispatch *rpc)
{
	struct mitee_tui_device *device;
	int ret;

	if (!owner || !rpc)
		return ERR_PTR(-EINVAL);
	device = kzalloc(sizeof(*device), GFP_KERNEL);
	if (!device)
		return ERR_PTR(-ENOMEM);
	kref_init(&device->refs);
	mutex_init(&device->io_lock);
	mutex_init(&device->register_lock);
	mitee_tui_shm_init(&device->pool);
	mitee_tui_init(&device->tui, &device->pool);
	device->owner = owner;
	device->rpc = rpc;
	/* Stock TUI class devices have no physical-device parent. */
	ret = mitee_tui_publish(device, NULL, 0);
	if (!ret)
		ret = mitee_tui_publish(device, NULL, 1);
	if (ret) {
		mitee_tui_device_unregister(device);
		return ERR_PTR(ret);
	}
	/* Publish initialized state to open before admitting any users. */
	smp_store_release(&device->published, true);
	return device;
}

void mitee_tui_device_cancel(struct mitee_tui_device *device)
{
	mitee_tui_cancel(&device->tui);
}

void mitee_tui_device_unregister(struct mitee_tui_device *device)
{
	/* Withdraw open admission before cancelling and deleting endpoints. */
	smp_store_release(&device->published, false);
	mitee_tui_device_cancel(device);
	mitee_tui_unpublish(device);
	mutex_lock(&device->register_lock);
	if (device->registered)
		mitee_rpc_callback_unregister(device->rpc, 1, 3);
	mutex_lock(&device->io_lock);
	device->detached = true;
	mitee_tui_close(&device->tui);
	mitee_tui_shm_close(&device->pool);
	device->owner = NULL;
	device->rpc = NULL;
	mutex_unlock(&device->io_lock);
	mutex_unlock(&device->register_lock);
	/* Open cdev files retain endpoints/context; font fds and VMAs retain SHM. */
	kref_put(&device->refs, mitee_tui_device_release);
}
