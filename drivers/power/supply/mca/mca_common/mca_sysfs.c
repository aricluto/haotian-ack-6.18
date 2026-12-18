// SPDX-License-Identifier: GPL-2.0
/*
 * mca_sysfs.c
 *
 * mca sysfs driver
 *
 * Copyright (c) 2023-2023 Xiaomi Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 */
#include <mca/common/mca_sysfs.h>
#include <linux/version.h>
#include <linux/srcu.h>

#include "mca_sysfs_lifecycle.h"

#define MCA_SYSFS_DEFAULT_DEV_NUM 5

#define MCA_DBG_ROOT_DIR "charger_debug"

/* Class/device nodes are registry-owned and never escape a SRCU read section. */
static LIST_HEAD(g_mca_sysfs_list_header);
static DEFINE_MUTEX(g_mca_sysfs_class_lock);
DEFINE_STATIC_SRCU(mca_sysfs_registry_srcu);
DEFINE_STATIC_SRCU(mca_sysfs_remove_srcu);
static bool g_mca_sysfs_closing;

const char *g_mca_sysfs_dev_name_list[MCA_SYSFS_DEFAULT_DEV_NUM] = {
	"charger", "fuelgauge", "typec", "battery", "hw_monitor",
};

/* Caller holds the registry mutex. */
static struct mca_sysfs_class_node *
mca_sysfs_get_class_node(const char *cls_name)
{
	struct mca_sysfs_class_node *node;

	list_for_each_entry(node, &g_mca_sysfs_list_header, node)
		if (!strcmp(node->class_name, cls_name))
			return node;
	return NULL;
}

/* Caller holds a SRCU read section, including device creation/publication. */
static struct mca_sysfs_class_node *
mca_sysfs_get_or_create_class(const char *cls_name)
{
	struct mca_sysfs_class_node *node;
	int ret;

	mutex_lock(&g_mca_sysfs_class_lock);
	if (g_mca_sysfs_closing) {
		node = ERR_PTR(-EPROBE_DEFER);
		goto out;
	}
	node = mca_sysfs_get_class_node(cls_name);
	if (node)
		goto out;
	node = kzalloc(sizeof(*node), GFP_KERNEL);
	if (!node) {
		node = ERR_PTR(-ENOMEM);
		goto out;
	}
	node->class_name = kstrdup(cls_name, GFP_KERNEL);
	if (!node->class_name) {
		ret = -ENOMEM;
		goto free_node;
	}
	node->mca_class = class_create(cls_name);
	if (IS_ERR_OR_NULL(node->mca_class)) {
		ret = node->mca_class ? PTR_ERR(node->mca_class) : -ENOMEM;
		kfree(node->class_name);
		goto free_node;
	}
	INIT_LIST_HEAD(&node->dev_list_header);
	list_add_tail(&node->node, &g_mca_sysfs_list_header);
	goto out;
free_node:
	kfree(node);
	node = ERR_PTR(ret);
out:
	mutex_unlock(&g_mca_sysfs_class_lock);
	return node;
}

/* Borrowed device remains registered until the enclosing SRCU read unlock. */
static struct device *mca_sysfs_get_device(const char *cls_name, const char *name)
{
	struct mca_sysfs_class_node *class_node;
	struct mca_sysfs_dev_node *node;
	struct device *dev = NULL;

	mutex_lock(&g_mca_sysfs_class_lock);
	if (g_mca_sysfs_closing)
		goto out;
	class_node = mca_sysfs_get_class_node(cls_name);
	if (!class_node)
		goto out;
	list_for_each_entry(node, &class_node->dev_list_header, node) {
		if (!strcmp(node->name, name)) {
			dev = node->dev;
			break;
		}
	}
out:
	mutex_unlock(&g_mca_sysfs_class_lock);
	return dev;
}

static struct device *
mca_sysfs_add_device(struct mca_sysfs_class_node *class_node,
		     const char *name, const struct attribute_group *group)
{
	struct mca_sysfs_dev_node *node;
	struct device *dev;
	int ret;

	node = kzalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		return ERR_PTR(-ENOMEM);
	node->name = kstrdup(name, GFP_KERNEL);
	if (!node->name) {
		ret = -ENOMEM;
		goto free_node;
	}
	dev = device_create(class_node->mca_class, NULL, 0, NULL, "%s", name);
	if (IS_ERR_OR_NULL(dev)) {
		ret = dev ? PTR_ERR(dev) : -ENOMEM;
		goto free_name;
	}
	if (group) {
		ret = sysfs_create_group(&dev->kobj, group);
		if (ret)
			goto unregister;
	}
	node->dev = dev;
	mutex_lock(&g_mca_sysfs_class_lock);
	if (g_mca_sysfs_closing) {
		mutex_unlock(&g_mca_sysfs_class_lock);
		ret = -EPROBE_DEFER;
		goto unregister;
	}
	list_add_tail(&node->node, &class_node->dev_list_header);
	mutex_unlock(&g_mca_sysfs_class_lock);
	return dev;
unregister:
	/* device_unregister consumes the one device_create reference. */
	device_unregister(dev);
free_name:
	kfree(node->name);
free_node:
	kfree(node);
	return ERR_PTR(ret);
}

struct device *mca_sysfs_create_group(const char *cls_name,
				      const char *dev_name,
				      const struct attribute_group *group)
{
	struct mca_sysfs_class_node *class_node;
	struct device *dev;
	int idx;

	if (!cls_name || !dev_name || !group)
		return NULL;
	idx = srcu_read_lock(&mca_sysfs_registry_srcu);
	class_node = mca_sysfs_get_or_create_class(cls_name);
	dev = IS_ERR(class_node) ? ERR_CAST(class_node) :
		mca_sysfs_add_device(class_node, dev_name, group);
	srcu_read_unlock(&mca_sysfs_registry_srcu, idx);
	return IS_ERR(dev) ? NULL : dev;
}
EXPORT_SYMBOL(mca_sysfs_create_group);

void mca_sysfs_remove_group(const char *cls_name, struct device *dev,
			    const struct attribute_group *group)
{
	struct mca_sysfs_class_node *class_node;
	struct mca_sysfs_dev_node *node, *owned = NULL;
	int idx;

	if (!cls_name || !dev || !group)
		return;
	idx = srcu_read_lock(&mca_sysfs_remove_srcu);
	mutex_lock(&g_mca_sysfs_class_lock);
	class_node = mca_sysfs_get_class_node(cls_name);
	if (class_node) {
		list_for_each_entry(node, &class_node->dev_list_header, node) {
			if (node->dev == dev) {
				list_del(&node->node);
				owned = node;
				break;
			}
		}
	}
	mutex_unlock(&g_mca_sysfs_class_lock);
	if (!owned)
		goto out;
	/* No registry mutex is held while waiting for attribute callbacks. */
	synchronize_srcu(&mca_sysfs_registry_srcu);
	sysfs_remove_group(&dev->kobj, group);
	device_unregister(dev);
	kfree(owned->name);
	kfree(owned);
out:
	srcu_read_unlock(&mca_sysfs_remove_srcu, idx);
}
EXPORT_SYMBOL(mca_sysfs_remove_group);

int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				struct device *target_dev,
				const struct attribute_group *group)
{
	struct device *dev;
	int idx, ret = -EPROBE_DEFER;

	if (!dev_name || !link_name || !target_dev || !group)
		return -EINVAL;
	idx = srcu_read_lock(&mca_sysfs_registry_srcu);
	dev = mca_sysfs_get_device("xm_power", dev_name);
	if (!dev)
		goto out;
	ret = sysfs_create_group(&target_dev->kobj, group);
	if (ret)
		goto out;
	ret = sysfs_create_link(&dev->kobj, &target_dev->kobj, link_name);
	if (ret)
		sysfs_remove_group(&target_dev->kobj, group);
out:
	srcu_read_unlock(&mca_sysfs_registry_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(mca_sysfs_create_link_group);

void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
				 struct device *target_dev,
				 const struct attribute_group *group)
{
	struct device *dev;
	int idx;

	if (!dev_name || !link_name || !target_dev || !group)
		return;
	/* Remove target attributes even if their link host is already gone. */
	sysfs_remove_group(&target_dev->kobj, group);
	idx = srcu_read_lock(&mca_sysfs_registry_srcu);
	dev = mca_sysfs_get_device("xm_power", dev_name);
	if (dev)
		sysfs_remove_link(&dev->kobj, link_name);
	srcu_read_unlock(&mca_sysfs_registry_srcu, idx);
}
EXPORT_SYMBOL(mca_sysfs_remove_link_group);

int mca_sysfs_create_files(const char *dev_name,
			   struct mca_sysfs_attr_info *attr, const int attr_size)
{
	struct device *dev;
	int idx, ret = -1;

	if (!dev_name || !attr || attr_size < 0)
		return -1;
	idx = srcu_read_lock(&mca_sysfs_registry_srcu);
	dev = mca_sysfs_get_device("xm_power", dev_name);
	if (!dev)
		goto out;
	ret = 0;
	for (int i = 0; i < attr_size; i++) {
		ret = sysfs_create_file(&dev->kobj, &attr[i].attr.attr);
		if (ret) {
			/* The failed file may belong to an earlier caller. */
			while (i-- > 0)
				sysfs_remove_file(&dev->kobj, &attr[i].attr.attr);
			break;
		}
	}
out:
	srcu_read_unlock(&mca_sysfs_registry_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(mca_sysfs_create_files);

void mca_sysfs_init_attrs(struct attribute **attrs,
			  struct mca_sysfs_attr_info *attr_info, int size)
{
	int i;

	if (!attrs || !attr_info || size < 0)
		return;

	for (i = 0; i < size; i++)
		attrs[i] = &attr_info[i].attr.attr;

	attrs[size] = NULL;
}
EXPORT_SYMBOL(mca_sysfs_init_attrs);

struct mca_sysfs_attr_info *
mca_sysfs_lookup_attr(const char *name, struct mca_sysfs_attr_info *attr_info,
		      int size)
{
	int i;

	if (!name || !attr_info)
		return NULL;

	for (i = 0; i < size; i++) {
		if (!strcmp(name, attr_info[i].attr.attr.name))
			return &attr_info[i];
	}

	return NULL;
}
EXPORT_SYMBOL(mca_sysfs_lookup_attr);

static void mca_sysfs_cleanup(void)
{
	LIST_HEAD(retired);
	struct mca_sysfs_class_node *class_node, *next_class;
	struct mca_sysfs_dev_node *node, *next_node;

	mutex_lock(&g_mca_sysfs_class_lock);
	g_mca_sysfs_closing = true;
	list_splice_init(&g_mca_sysfs_list_header, &retired);
	mutex_unlock(&g_mca_sysfs_class_lock);
	synchronize_srcu(&mca_sysfs_registry_srcu);
	synchronize_srcu(&mca_sysfs_remove_srcu);
	list_for_each_entry_safe(class_node, next_class, &retired, node) {
		list_for_each_entry_safe(node, next_node,
					 &class_node->dev_list_header, node) {
			list_del(&node->node);
			device_unregister(node->dev);
			kfree(node->name);
			kfree(node);
		}
		list_del(&class_node->node);
		class_destroy(class_node->mca_class);
		kfree(class_node->class_name);
		kfree(class_node);
	}
}

static int mca_sysfs_init(void)
{
	struct mca_sysfs_class_node *class_node;
	struct device *dev;
	int idx, ret = 0;

	mutex_lock(&g_mca_sysfs_class_lock);
	g_mca_sysfs_closing = false;
	mutex_unlock(&g_mca_sysfs_class_lock);
	idx = srcu_read_lock(&mca_sysfs_registry_srcu);
	class_node = mca_sysfs_get_or_create_class("xm_power");
	if (IS_ERR(class_node)) {
		ret = PTR_ERR(class_node);
		goto out;
	}
	for (int i = 0; i < MCA_SYSFS_DEFAULT_DEV_NUM; i++) {
		dev = mca_sysfs_add_device(class_node,
					   g_mca_sysfs_dev_name_list[i], NULL);
		if (IS_ERR(dev)) {
			ret = PTR_ERR(dev);
			break;
		}
	}
out:
	srcu_read_unlock(&mca_sysfs_registry_srcu, idx);
	if (ret)
		mca_sysfs_cleanup();
	return ret;
}

#ifdef CONFIG_DEBUG_FS
static struct dentry *g_mca_dbg_dir;
static DEFINE_MUTEX(g_mca_debugfs_dir_lock);
static LIST_HEAD(g_mca_debugfs_groups);

struct mca_debugfs_group {
	struct list_head node;
	struct mca_debugfs_attr_data *attrs;
	struct dentry **files;
	int file_count;
};

static int mca_debugfs_template_show(struct seq_file *s, void *d)
{
	struct mca_debugfs_attr_data *pattr = s->private;
	char *buf = NULL;
	ssize_t ret;

	if (!pattr || !pattr->attr_info || !pattr->attr_info->show) {
		pr_err("invalid show\n");
		return -EINVAL;
	}

	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	ret = pattr->attr_info->show(pattr, buf);
	if (ret >= 0) {
		if (ret > PAGE_SIZE) {
			ret = -EOVERFLOW;
		} else {
			seq_write(s, buf, ret);
			ret = 0;
		}
	}
	kfree(buf);

	return ret;
}

static ssize_t mca_debugfs_template_write(struct file *file,
					  const char __user *data, size_t size,
					  loff_t *ppos)
{
	struct mca_debugfs_attr_data *pattr = NULL;
	char *buf = NULL;
	int ret;

	pattr = ((struct seq_file *)file->private_data)->private;
	if (!pattr || !pattr->attr_info || !pattr->attr_info->store) {
		pr_err("invalid store\n");
		return -EINVAL;
	}

	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	if (size >= PAGE_SIZE) {
		pr_err("input too long\n");
		kfree(buf);
		return -ENOMEM;
	}

	if (copy_from_user(buf, data, size)) {
		pr_err("can not copy data form user to kernel\n");
		kfree(buf);
		return -ENOSPC;
	}
	buf[size] = '\0';

	ret = pattr->attr_info->store(pattr, buf, size);
	kfree(buf);

	pr_err("store: %s ret=%d\n", pattr->attr_info->file, ret);
	return ret;
}

static int mca_debugfs_template_open(struct inode *inode, struct file *file)
{
	return single_open(file, mca_debugfs_template_show, inode->i_private);
}

static const struct file_operations mca_debugfs_template_fops = {
	.owner = THIS_MODULE,
	.open = mca_debugfs_template_open,
	.read = seq_read,
	.write = mca_debugfs_template_write,
	.release = single_release,
};

/* Caller holds the directory mutex; the returned reference needs dput(). */
static struct dentry *mca_debugfs_get_or_create_dir(const char *dir_name)
{
	struct dentry *dir;

	if (IS_ERR_OR_NULL(g_mca_dbg_dir))
		return ERR_PTR(-ENODEV);
	dir = debugfs_lookup(dir_name, g_mca_dbg_dir);
	if (dir)
		return dir;
	dir = debugfs_create_dir(dir_name, g_mca_dbg_dir);
	if (!IS_ERR_OR_NULL(dir))
		dget(dir);
	return dir;
}

int mca_debugfs_create_group(const char *dir_name,
			     struct mca_debugfs_attr_info *attr_info,
			     const int attr_size, void *dev_data)
{
	struct mca_debugfs_group *group;
	struct dentry *dir;
	int i, ret;

	if (!dir_name || !attr_info || attr_size <= 0)
		return -EINVAL;
	group = kzalloc(sizeof(*group), GFP_KERNEL);
	if (!group)
		return -ENOMEM;
	group->file_count = attr_size;
	group->attrs = kcalloc(attr_size, sizeof(*group->attrs), GFP_KERNEL);
	group->files = kcalloc(attr_size, sizeof(*group->files), GFP_KERNEL);
	if (!group->attrs || !group->files) {
		ret = -ENOMEM;
		goto free_group;
	}

	mutex_lock(&g_mca_debugfs_dir_lock);
	dir = mca_debugfs_get_or_create_dir(dir_name);
	if (IS_ERR_OR_NULL(dir)) {
		ret = dir ? PTR_ERR(dir) : -ENOMEM;
		goto unlock;
	}
	for (i = 0; i < attr_size; i++) {
		group->attrs[i].attr_info = &attr_info[i];
		group->attrs[i].private = dev_data;
		group->files[i] = debugfs_create_file(attr_info[i].file,
						      attr_info[i].mode, dir, &group->attrs[i],
						      &mca_debugfs_template_fops);
		if (IS_ERR_OR_NULL(group->files[i])) {
			ret = group->files[i] ? PTR_ERR(group->files[i]) : -ENOMEM;
			/* Removal drains active file operations before freeing attrs. */
			while (i-- > 0)
				debugfs_remove(group->files[i]);
			dput(dir);
			goto unlock;
		}
	}
	dput(dir);
	list_add_tail(&group->node, &g_mca_debugfs_groups);
	mutex_unlock(&g_mca_debugfs_dir_lock);
	return 0;
unlock:
	mutex_unlock(&g_mca_debugfs_dir_lock);
free_group:
	kfree(group->files);
	kfree(group->attrs);
	kfree(group);
	return ret;
}
EXPORT_SYMBOL(mca_debugfs_create_group);

void mca_debugfs_remove_data(void *data)
{
	struct mca_debugfs_group *group, *next;
	int i;

	if (!data)
		return;
	mutex_lock(&g_mca_debugfs_dir_lock);
	list_for_each_entry_safe(group, next, &g_mca_debugfs_groups, node) {
		if (group->attrs[0].private != data)
			continue;
		for (i = 0; i < group->file_count; i++)
			debugfs_remove(group->files[i]);
		list_del(&group->node);
		kfree(group->files);
		kfree(group->attrs);
		kfree(group);
	}
	mutex_unlock(&g_mca_debugfs_dir_lock);
}
EXPORT_SYMBOL(mca_debugfs_remove_data);

static int mca_debugfs_init(void)
{
	int ret;

	g_mca_dbg_dir = debugfs_create_dir(MCA_DBG_ROOT_DIR, NULL);
	if (IS_ERR_OR_NULL(g_mca_dbg_dir)) {
		ret = g_mca_dbg_dir ? PTR_ERR(g_mca_dbg_dir) : -ENOMEM;
		g_mca_dbg_dir = NULL;
		return ret;
	}
	return 0;
}

static void mca_debugfs_cleanup(void)
{
	struct mca_debugfs_group *group, *tmp;

	mutex_lock(&g_mca_debugfs_dir_lock);
	debugfs_remove_recursive(g_mca_dbg_dir);
	g_mca_dbg_dir = NULL;
	list_for_each_entry_safe(group, tmp, &g_mca_debugfs_groups, node) {
		list_del(&group->node);
		kfree(group->files);
		kfree(group->attrs);
		kfree(group);
	}
	mutex_unlock(&g_mca_debugfs_dir_lock);
}
#else
int mca_debugfs_create_group(const char *dir_name,
			     struct mca_debugfs_attr_info *attr_info,
			     const int attr_size, void *dev_data)
{
	return 0;
}
EXPORT_SYMBOL(mca_debugfs_create_group);

void mca_debugfs_remove_data(void *data)
{
}
EXPORT_SYMBOL(mca_debugfs_remove_data);

static int mca_debugfs_init(void)
{
	return 0;
}

static void mca_debugfs_cleanup(void)
{
}
#endif

static int __init mca_fs_init(void)
{
	int ret = mca_sysfs_init();

	if (ret)
		return ret;
	mca_debugfs_init();
	return 0;
}

static void __exit mca_fs_exit(void)
{
	mca_sysfs_cleanup();
	mca_debugfs_cleanup();
}

module_init(mca_fs_init);
module_exit(mca_fs_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("sysfs for xiaomi power driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
