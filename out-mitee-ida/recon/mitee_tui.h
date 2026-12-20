/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TUI_H
#define _MITEE_TUI_H
#include <linux/cdev.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/refcount.h>
#include <linux/types.h>
#include <linux/wait.h>
#include "mitee_msgq_owner.h"
#include "mitee_rpc.h"
#include "mitee_tui_shm.h"

struct mitee_tui_device;

struct optee_msg_param_value {
	u64 a;
	u64 b;
	u64 c;
};

struct mitee_tui_command {
	__u32 id;
};

struct mitee_tui_response {
	__u32 id;
	__u32 ve;
	union {
		struct {
			__u32 width;
			__u32 N1_CONS;
			__u32 dpi;
		} maximum;
		struct {
			char name[16];
			__s32 fd;
			__s32 id;
			__u64 size;
		} font;
	} data;
};

struct mitee_tui_screen {
	u64 width;
	u64 N1_CONS;
	u32 vendor;
	u32 reserved;
	u64 address;
};

struct mitee_tui_ack_buffer {
	__u64 u32_data;
	__u64 size;
};

struct mitee_tui_alloc {
	char name[16];
	__u64 size;
	__u32 flags;
	__s32 id;
	__s32 fd;
	__u32 reserved;
};

struct mitee_tui {
	struct mutex call_lock;
	struct mutex lock;
	struct completion response_ready;
	wait_queue_head_t event;
	struct mitee_tui_shm_pool *shm_pool;
	struct mitee_tui_shm *font;
	u64 font_size;
	struct mitee_tui_response response;
	u32 id;
	u32 clients;
	bool pending;
	bool et;
	bool event_active;
	bool closed;
};

struct mitee_tui_endpoint {
	struct cdev cdev;
	struct device dev;
	struct class *class;
	struct mitee_tui_device *context;
};

struct mitee_tui_device {
	refcount_t refs;
	struct mutex io_lock;
	struct mutex register_lock;
	struct mitee_tui tui;
	struct mitee_tui_shm_pool shm_pool;
	struct mitee_msgq_owner *owner;
	struct mitee_rpc_dispatch *rpc;
	struct mitee_tui_endpoint *endpoints[2];
	u32 token;
	bool published;
	bool nlock;
	bool ie_t;
	bool detached;
};

void mitee_tui_init(struct mitee_tui *tui, struct mitee_tui_shm_pool *pool);
int mitee_tui_client_open(struct mitee_tui *tui);
void mitee_tui_client_release(struct mitee_tui *tui);
int mitee_tui_poll_event(struct mitee_tui *tui);
int mitee_tui_receive(struct mitee_tui *tui, struct mitee_tui_command *id);
int mitee_tui_ack(struct mitee_tui *tui,
		  const struct mitee_tui_response *resp);
u32 mitee_tui_rpc(void *data, struct optee_msg_param_value *value,
		  void *buffer, u32 size, void *out);
u32 mitee_tui_request(struct mitee_tui *tui, u32 id,
		      struct mitee_tui_response *resp);
void mitee_tui_cancel(struct mitee_tui *tui);
void mitee_tui_close(struct mitee_tui *tui);

struct mitee_tui_device *mitee_tui_device_create(void *parent,
						struct mitee_msgq_owner *owner,
						struct mitee_rpc_dispatch *rpc);
int mitee_tui_publish(struct mitee_tui_device *device, int supplicant);
void mitee_tui_device_unregister(struct mitee_tui_device *device);
void mitee_tui_device_cancel(struct mitee_tui_device *device);
void mitee_tui_endpoint_release(struct device *dev);
__poll_t mitee_tui_poll(struct file *file, poll_table *wait);
long mitee_tui_ioctl(struct file *file, unsigned int cmd, unsigned long arg);
int mitee_tui_open(struct inode *inode, struct file *file);
int mitee_tui_release(struct inode *inode, struct file *file);
int mitee_tui_ack_ioctl(struct mitee_tui_device *device, void __user *arg);
int mitee_tui_notify_cancel(struct mitee_tui_device *device);
int mitee_tui_alloc_ioctl(struct mitee_tui_device *device, void __user *arg);
int mitee_tui_free_ioctl(struct mitee_tui_device *device, void __user *arg);
int mitee_tui_fd_mmap(struct file *file, struct vm_area_struct *vma);
int mitee_tui_fd_release(struct inode *inode, struct file *file);

#endif
