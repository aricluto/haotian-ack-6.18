/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_CLIENT_H
#define _MITEE_CLIENT_H
#include <linux/types.h>
#include "mitee_core.h"
#include "mitee_params.h"

struct file;
struct inode;
struct mitee_rpc_span;
struct mitee_tee;

int mitee_client_device_init(struct mitee_tee *tee);
int mitee_client_open(struct tee_context *ctx);
void mitee_client_release(struct tee_context *ctx);
int mitee_client_file_open(struct inode *inode, struct file *file);
int mitee_client_file_release(struct inode *inode, struct file *file);
long mitee_client_ioctl(struct file *file, unsigned int cmd,
			unsigned long arg);

int mitee_buffer_resolve(void *data, u64 id, u64 addr, u64 size, u64 attr,
			 struct mitee_rpc_span *span);
void mitee_buffer_release(void *data, struct mitee_rpc_span *span);

extern const struct tee_driver_ops mitee_client_ops;
extern const struct tee_desc mitee_client_desc;

#endif
