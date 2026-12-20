// SPDX-License-Identifier: GPL-2.0-only
#include <linux/anon_inodes.h>
#include <linux/atomic.h>
#include <linux/cdev.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include "mitee_tui.h"

enum {
	MITEE_TUI_IOCTL_RECV = 0x7402,
	MITEE_TUI_IOCTL_ACK = 0x7403,
	MITEE_TUI_IOCTL_NOTIFY_CANCEL = 0x7405,
	MITEE_TUI_IOCTL_REGISTER = 0x7406,
	MITEE_TUI_IOCTL_ALLOC = 0x7407,
	MITEE_TUI_IOCTL_FREE = 0x7408,
};

static const struct file_operations mitee_tui_fd_ops = {
	.owner = THIS_MODULE,
	.mmap = mitee_tui_fd_mmap,
	.release = mitee_tui_fd_release,
};

static const struct file_operations mitee_tui_ops = {
	.owner = THIS_MODULE,
	.poll = mitee_tui_poll,
	.unlocked_ioctl = mitee_tui_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.open = mitee_tui_open,
	.release = mitee_tui_release,
};

void mitee_tui_init(struct mitee_tui *tui, struct mitee_tui_shm_pool *pool)
{
	memset(tui, 0, sizeof(*tui));
	mutex_init(&tui->call_lock);
	mutex_init(&tui->lock);
	init_completion(&tui->response_ready);
	init_waitqueue_head(&tui->event);
	tui->shm_pool = pool;
}

int mitee_tui_client_open(struct mitee_tui *tui)
{
	int ret;

	mutex_lock(&tui->lock);
	if (tui->closed) {
		ret = -ESHUTDOWN;
	} else if (tui->clients == (u32)-1) {
		ret = -EOVERFLOW;
	} else {
		ret = 0;
		tui->clients++;
	}
	mutex_unlock(&tui->lock);
	return ret;
}

void mitee_tui_client_release(struct mitee_tui *tui)
{
	mutex_lock(&tui->lock);
	if (tui->clients != 0) {
		tui->clients--;
		if (tui->clients == 0 && tui->pending) {
			tui->closed = true;
			complete_all(&tui->response_ready);
			wake_up_all(&tui->event);
		}
	}
	mutex_unlock(&tui->lock);
}

int mitee_tui_poll_event(struct mitee_tui *tui)
{
	int ret;

	mutex_lock(&tui->lock);
	if (tui->closed)
		ret = -ESHUTDOWN;
	else
		ret = tui->event_active;
	tui->event_active = false;
	mutex_unlock(&tui->lock);
	return ret;
}

int mitee_tui_receive(struct mitee_tui *tui, struct mitee_tui_command *cmd)
{
	int ret;

	mutex_lock(&tui->lock);
	if (tui->closed) {
		ret = -ESHUTDOWN;
	} else {
		ret = 0;
		cmd->id = tui->id;
	}
	mutex_unlock(&tui->lock);
	return ret;
}

int mitee_tui_ack(struct mitee_tui *tui,
		  const struct mitee_tui_response *resp)
{
	int ret;

	mutex_lock(&tui->lock);
	if (tui->closed) {
		ret = -ESHUTDOWN;
	} else if (tui->pending && !tui->et &&
		   resp->id == tui->id && resp->ve <= 2) {
		memcpy(&tui->response, resp, sizeof(tui->response));
		tui->et = true;
		complete(&tui->response_ready);
		ret = 0;
	} else {
		ret = -EINVAL;
	}
	mutex_unlock(&tui->lock);
	return ret;
}

u32 mitee_tui_request(struct mitee_tui *tui, u32 id,
		      struct mitee_tui_response *resp)
{
	u32 ret = 3;
	unsigned long done;

	mutex_lock(&tui->lock);
	if (tui->closed || tui->clients == 0) {
		ret = 3;
		goto out;
	}
	memset(&tui->response, 0, sizeof(tui->response));
	reinit_completion(&tui->response_ready);
	tui->id = id;
	ret = 3;
	tui->pending = true;
	tui->et = false;
	tui->event_active = true;
	wake_up_all(&tui->event);
	mutex_unlock(&tui->lock);
	done = wait_for_completion_timeout(&tui->response_ready,
					   msecs_to_jiffies(5000));
	mutex_lock(&tui->lock);
	if (!tui->closed && tui->clients != 0) {
		if (done) {
			if (tui->et) {
				memcpy(resp, &tui->response, sizeof(*resp));
				if (tui->response.ve == 0)
					ret = 0;
				else if (tui->response.ve == 1)
					ret = 3;
				else
					ret = 1;
			}
		} else {
			tui->closed = true;
			wake_up_all(&tui->event);
			ret = 8;
		}
	}
	tui->id = 0;
	tui->pending = false;
	tui->event_active = false;
out:
	mutex_unlock(&tui->lock);
	return ret;
}

void mitee_tui_cancel(struct mitee_tui *tui)
{
	mutex_lock(&tui->lock);
	tui->closed = true;
	complete_all(&tui->response_ready);
	wake_up_all(&tui->event);
	mutex_unlock(&tui->lock);
}

void mitee_tui_close(struct mitee_tui *tui)
{
	mutex_lock(&tui->lock);
	tui->closed = true;
	complete_all(&tui->response_ready);
	wake_up_all(&tui->event);
	mutex_unlock(&tui->lock);
	mutex_lock(&tui->call_lock);
	if (tui->font) {
		mitee_tui_shm_retire(tui->shm_pool, tui->font);
		mitee_tui_shm_put(tui->font);
		tui->font = NULL;
		tui->font_size = 0;
	}
	mutex_unlock(&tui->call_lock);
}

u32 mitee_tui_rpc(void *data, struct optee_msg_param_value *value,
		  void *buffer, u32 size, void *out_ptr)
{
	struct mitee_tui *tui = data;
	u32 *out = out_ptr;
	struct mitee_tui_response resp;
	struct mitee_tui_shm *shm;
	u64 offset, font_size, remaining, len, consumed;
	u32 cmd;
	u32 ret = 5;
	u64 *words;

	if (!tui || !value || !out)
		return 5;
	*out = 0;
	cmd = (u32)value->a;
	mutex_lock(&tui->call_lock);
	if (tui->closed) {
		ret = 3;
		goto out;
	}
	memset(&resp, 0, sizeof(resp));
	if (cmd <= 1) {
		if (cmd == 0) {
			ret = (u32)-1;
			goto out;
		}
		ret = 5;
		if (buffer && size >= 0x20) {
			ret = mitee_tui_request(tui, 1, &resp);
			if (ret == 0) {
				words = buffer;
				words[2] = 0;
				words[3] = 0;
				words[0] = resp.data.maximum.width;
				words[1] = resp.data.maximum.N1_CONS;
				*out = 32;
			}
		}
		goto out;
	}
	if (cmd - 2 < 2) {
		ret = mitee_tui_request(tui, cmd, &resp);
		if (ret != 0 || cmd != 3)
			goto out;
		value->a = 0;
		if (tui->font) {
			mitee_tui_shm_retire(tui->shm_pool, tui->font);
			mitee_tui_shm_put(tui->font);
			ret = 0;
			tui->font = NULL;
			tui->font_size = 0;
			goto out;
		}
		ret = 0;
		goto out;
	}
	if (cmd == 4) {
		if (!buffer) {
			ret = 5;
			goto out;
		}
		if (value->b - 1 >= (u64)size) {
			ret = 5;
			goto out;
		}
		offset = value->c;
		if (offset != 0) {
			if (!tui->font) {
				ret = 5;
				goto out;
			}
			font_size = tui->font_size;
		} else {
			if (tui->font) {
				mitee_tui_shm_retire(tui->shm_pool, tui->font);
				mitee_tui_shm_put(tui->font);
				tui->font = NULL;
				tui->font_size = 0;
			}
			memset(&resp, 0, sizeof(resp));
			ret = mitee_tui_request(tui, 4, &resp);
			if (ret != 0)
				goto out;
			shm = mitee_tui_shm_get(tui->shm_pool,
						resp.data.font.id);
			tui->font = shm;
			if (!shm) {
				ret = 5;
				goto out;
			}
			font_size = resp.data.font.size;
			tui->font_size = font_size;
			if (font_size == 0 || font_size > shm->size) {
				mitee_tui_shm_retire(tui->shm_pool, shm);
				ret = 5;
				mitee_tui_shm_put(tui->font);
				tui->font = NULL;
				tui->font_size = 0;
				goto out;
			}
		}
		if (font_size <= offset) {
			ret = 5;
			goto out;
		}
		remaining = font_size - offset;
		len = value->b < remaining ? value->b : remaining;
		memcpy(buffer, (u8 *)tui->font->buffer + offset, len);
		consumed = offset == 0 ? tui->font_size : len;
		value->b = consumed;
		*out = (u32)len;
		if (len != font_size - offset || !tui->font) {
			ret = 0;
			goto out;
		}
		mitee_tui_shm_retire(tui->shm_pool, tui->font);
		ret = 0;
		mitee_tui_shm_put(tui->font);
		tui->font = NULL;
		tui->font_size = 0;
		goto out;
	}
	ret = 1;
out:
	mutex_unlock(&tui->call_lock);
	return ret;
}

int mitee_tui_notify_cancel(struct mitee_tui_device *device)
{
	union mitee_call_args args;
	u32 token;
	int ret;

	if (device->nlock) {
		token = device->token;
	} else {
		memset(&args, 0, sizeof(args));
		args.keys[0] = 13;
		args.keys[1] = 0x1000A0B0C0DULL;
		ret = mitee_msgq_owner_call(device->owner, &args);
		if (ret != 0)
			return ret;
		token = (u32)args.keys[0];
		device->token = token;
		if (token - 1 > 0xFFFFFFFDu)
			return -EPROTO;
		device->nlock = true;
	}
	memset(&args, 0, sizeof(args));
	args.keys[0] = 13;
	args.keys[1] = (u64)token | 0x1020000000000ULL;
	args.keys[2] = 12;
	return mitee_msgq_owner_call(device->owner, &args);
}

int mitee_tui_ack_ioctl(struct mitee_tui_device *device, void __user *arg)
{
	struct mitee_tui_ack_buffer buf;
	struct mitee_tui_response resp;

	if (copy_from_user(&buf, arg, sizeof(buf)))
		return -EFAULT;
	if (buf.size < 8 || buf.size > 40)
		return -EINVAL;
	memset(&resp, 0, sizeof(resp));
	if (copy_from_user(&resp, (void __user *)(unsigned long)buf.u32_data,
			   buf.size))
		return -EFAULT;
	if (resp.ve != 0 ||
	    !((resp.id == 1 && buf.size < 16) ||
	      (resp.id == 4 && buf.size < 40)))
		return mitee_tui_ack(&device->tui, &resp);
	return -EINVAL;
}

int mitee_tui_alloc_ioctl(struct mitee_tui_device *device, void __user *arg)
{
	struct mitee_tui_alloc alloc;
	struct mitee_tui_shm *shm;
	struct file *file;
	int fd, ret;

	if (copy_from_user(&alloc, arg, sizeof(alloc)))
		return -EFAULT;
	if (alloc.flags != 0 || alloc.name[0] == 0 ||
	    !memchr(alloc.name, 0, sizeof(alloc.name)))
		return -EINVAL;
	shm = mitee_tui_shm_alloc(&device->shm_pool, alloc.size);
	if (IS_ERR(shm))
		return (int)PTR_ERR(shm);
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		ret = fd;
		goto fail;
	}
	refcount_inc(&shm->refs);
	file = anon_inode_getfile(alloc.name, &mitee_tui_fd_ops, shm, O_RDWR);
	if (IS_ERR(file)) {
		mitee_tui_shm_put(shm);
		put_unused_fd(fd);
		ret = (int)PTR_ERR(file);
		goto fail;
	}
	alloc.flags = 1;
	alloc.id = shm->id;
	alloc.fd = fd;
	alloc.reserved = 0;
	if (copy_to_user(arg, &alloc, sizeof(alloc))) {
		fput(file);
		put_unused_fd(fd);
		ret = -EFAULT;
		goto fail;
	}
	fd_install(fd, file);
	mitee_tui_shm_put(shm);
	return 0;
fail:
	mitee_tui_shm_retire(&device->shm_pool, shm);
	mitee_tui_shm_put(shm);
	return ret;
}

int mitee_tui_free_ioctl(struct mitee_tui_device *device, void __user *arg)
{
	struct mitee_tui_alloc alloc;

	if (copy_from_user(&alloc, arg, sizeof(alloc)))
		return -EFAULT;
	if (alloc.flags != 0)
		return -EINVAL;
	return mitee_tui_shm_remove(&device->shm_pool, alloc.id);
}

int mitee_tui_fd_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct mitee_tui_shm *shm = file->private_data;

	if (!mitee_tui_shm_range(shm, vma->vm_pgoff, vma_pages(vma)))
		return -EINVAL;
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
	return remap_vmalloc_range(vma, shm->buffer, vma->vm_pgoff);
}

int mitee_tui_fd_release(struct inode *inode, struct file *file)
{
	(void)inode;
	mitee_tui_shm_put(file->private_data);
	return 0;
}

__poll_t mitee_tui_poll(struct file *file, poll_table *wait)
{
	struct mitee_tui_endpoint *ep = file->private_data;
	struct mitee_tui_device *device = ep->context;
	int ret;

	poll_wait(file, &device->tui.event, wait);
	ret = mitee_tui_poll_event(&device->tui);
	if (ret < 0)
		return EPOLLERR | EPOLLHUP;
	return ret ? EPOLLIN | EPOLLRDNORM : 0;
}

long mitee_tui_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mitee_tui_endpoint *ep = file->private_data;
	struct mitee_tui_device *device = ep->context;
	struct mitee_tui_command id;
	int ret = -EINVAL;

	if ((cmd & 0xFF00) != 0x7400)
		return -EINVAL;
	if (cmd == MITEE_TUI_IOCTL_REGISTER) {
		bool tui_closed;

		mutex_lock(&device->register_lock);
		mutex_lock(&device->io_lock);
		if (device->detached) {
			mutex_unlock(&device->io_lock);
			ret = -ESHUTDOWN;
			goto out_reg;
		}
		tui_closed = device->tui.closed;
		mutex_unlock(&device->io_lock);
		if (!tui_closed) {
			ret = mitee_rpc_callback_register_context(
				device->rpc, 1, 3, mitee_tui_rpc,
				&device->tui);
			if (ret == 0)
				device->ie_t = true;
			goto out_reg;
		}
		ret = -ESHUTDOWN;
out_reg:
		mutex_unlock(&device->register_lock);
		return ret;
	}
	mutex_lock(&device->io_lock);
	if (device->detached || device->tui.closed) {
		ret = -ESHUTDOWN;
		goto out;
	}
	switch (cmd) {
	case 0x7401:
	case 0x7404:
		ret = 0;
		break;
	case MITEE_TUI_IOCTL_RECV:
		memset(&id, 0, sizeof(id));
		ret = mitee_tui_receive(&device->tui, &id);
		if (ret == 0) {
			if (copy_to_user((void __user *)arg, &id, 4))
				ret = -EFAULT;
			else
				ret = 0;
		}
		break;
	case MITEE_TUI_IOCTL_ACK:
		ret = mitee_tui_ack_ioctl(device, (void __user *)arg);
		break;
	case MITEE_TUI_IOCTL_NOTIFY_CANCEL:
		ret = mitee_tui_notify_cancel(device);
		break;
	case MITEE_TUI_IOCTL_ALLOC:
		ret = mitee_tui_alloc_ioctl(device, (void __user *)arg);
		break;
	case MITEE_TUI_IOCTL_FREE:
		ret = mitee_tui_free_ioctl(device, (void __user *)arg);
		break;
	default:
		ret = -ENOTTY;
		break;
	}
out:
	mutex_unlock(&device->io_lock);
	return ret;
}

int mitee_tui_open(struct inode *inode, struct file *file)
{
	struct mitee_tui_endpoint *ep =
		container_of(inode->i_cdev, struct mitee_tui_endpoint, cdev);
	struct mitee_tui_device *device;
	int ret;

	get_device(&ep->dev);
	device = ep->context;
	if (!smp_load_acquire(&device->published)) {
		ret = -EAGAIN;
		goto out;
	}
	ret = mitee_tui_client_open(&device->tui);
	if (ret)
		goto out;
	file->private_data = ep;
	return 0;
out:
	put_device(&ep->dev);
	return ret;
}

int mitee_tui_release(struct inode *inode, struct file *file)
{
	struct mitee_tui_endpoint *ep = file->private_data;

	(void)inode;
	mitee_tui_client_release(&ep->context->tui);
	put_device(&ep->dev);
	return 0;
}

int mitee_tui_publish(struct mitee_tui_device *device, int supplicant)
{
	const char *name = supplicant ? "mitee-tui-supp" : "mitee-tui";
	const char *cls_name = supplicant ? "tui_supp_cls" : "tui_cls";
	struct mitee_tui_endpoint *ep;
	struct class *cls;
	dev_t devt;
	int ret;

	ep = kzalloc(sizeof(*ep), GFP_KERNEL);
	if (!ep)
		return -ENOMEM;
	cls = class_create(cls_name);
	ep->class = cls;
	if (IS_ERR(cls)) {
		ret = (int)PTR_ERR(cls);
		kfree(ep);
		return ret;
	}
	ret = alloc_chrdev_region(&devt, 0, 1, name);
	if (ret) {
		class_destroy(ep->class);
		kfree(ep);
		return ret;
	}
	ep->context = device;
	refcount_inc(&device->refs);
	device_initialize(&ep->dev);
	ep->dev.release = mitee_tui_endpoint_release;
	ep->dev.parent = NULL;
	ep->dev.class = cls;
	ep->dev.devt = devt;
	ret = dev_set_name(&ep->dev, "%s", name);
	if (!ret) {
		cdev_init(&ep->cdev, &mitee_tui_ops);
		ep->cdev.owner = THIS_MODULE;
		ret = cdev_device_add(&ep->cdev, &ep->dev);
		if (!ret) {
			device->endpoints[supplicant] = ep;
			return 0;
		}
	}
	unregister_chrdev_region(devt, 1);
	class_destroy(ep->class);
	put_device(&ep->dev);
	return ret;
}

void mitee_tui_endpoint_release(struct device *dev)
{
	struct mitee_tui_endpoint *ep =
		container_of(dev, struct mitee_tui_endpoint, dev);
	struct mitee_tui_device *device = ep->context;

	if (refcount_dec_and_test(&device->refs))
		kfree(device);
	kfree(ep);
}

struct mitee_tui_device *mitee_tui_device_create(void *parent,
						 struct mitee_msgq_owner *owner,
						 struct mitee_rpc_dispatch *rpc)
{
	struct mitee_tui_device *device;
	int ret;

	(void)parent;
	if (!owner || !rpc)
		return ERR_PTR(-EINVAL);
	device = kzalloc(sizeof(*device), GFP_KERNEL);
	if (!device)
		return ERR_PTR(-ENOMEM);
	refcount_set(&device->refs, 1);
	mutex_init(&device->io_lock);
	mutex_init(&device->register_lock);
	mitee_tui_shm_init(&device->shm_pool);
	mitee_tui_init(&device->tui, &device->shm_pool);
	device->owner = owner;
	device->rpc = rpc;
	ret = mitee_tui_publish(device, 0);
	if (ret == 0)
		ret = mitee_tui_publish(device, 1);
	if (ret) {
		mitee_tui_device_unregister(device);
		return ERR_PTR(ret);
	}
	smp_store_release(&device->published, true);
	return device;
}

void mitee_tui_device_unregister(struct mitee_tui_device *device)
{
	struct mitee_tui_endpoint *ep;

	if (!device)
		return;
	smp_store_release(&device->published, false);
	mitee_tui_cancel(&device->tui);
	ep = device->endpoints[1];
	if (ep) {
		struct class *cls = ep->class;
		dev_t devt = ep->dev.devt;

		device->endpoints[1] = NULL;
		cdev_device_del(&ep->cdev, &ep->dev);
		put_device(&ep->dev);
		class_destroy(cls);
		unregister_chrdev_region(devt, 1);
	}
	ep = device->endpoints[0];
	if (ep) {
		struct class *cls = ep->class;
		dev_t devt = ep->dev.devt;

		device->endpoints[0] = NULL;
		cdev_device_del(&ep->cdev, &ep->dev);
		put_device(&ep->dev);
		class_destroy(cls);
		unregister_chrdev_region(devt, 1);
	}
	mutex_lock(&device->register_lock);
	if (device->ie_t)
		mitee_rpc_callback_unregister(device->rpc, 1, 3);
	mutex_lock(&device->io_lock);
	device->detached = true;
	mitee_tui_close(&device->tui);
	mitee_tui_shm_close(&device->shm_pool);
	device->owner = NULL;
	device->rpc = NULL;
	mutex_unlock(&device->io_lock);
	mutex_unlock(&device->register_lock);
	if (refcount_dec_and_test(&device->refs))
		kfree(device);
}

void mitee_tui_device_cancel(struct mitee_tui_device *device)
{
	mitee_tui_cancel(&device->tui);
}

