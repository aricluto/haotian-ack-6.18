// SPDX-License-Identifier: GPL-2.0
/*
 * mca_event.c
 *
 *mca process event driver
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
#include <linux/init.h>
#include <linux/module.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/srcu.h>
#include <mca/common/mca_sysfs.h>
#include <mca/common/mca_event.h>

struct mca_event_dev {
	struct device *dev;
	struct kobject *sysfs_ne;
	struct mutex block_notify_mutex;
};

enum mca_event_sysfs_list {
	MCA_EVENT_SYSFS_TRIGGER = 0,
};

static struct mca_event_dev __rcu *g_mca_event_dev;
DEFINE_STATIC_SRCU(mca_event_srcu);
static DEFINE_MUTEX(mca_event_lifecycle_lock);
static bool mca_event_heads_ready;
static struct blocking_notifier_head g_mca_event_bnh[MCA_EVENT_TYPE_END];

int mca_event_block_notify_register(unsigned int type,
				    struct notifier_block *nb)
{
	int idx, ret = -EPROBE_DEFER;

	idx = srcu_read_lock(&mca_event_srcu);
	if (!srcu_dereference(g_mca_event_dev, &mca_event_srcu))
		goto out;
	if (type >= MCA_EVENT_TYPE_END || !nb) {
		ret = 0;
		goto out;
	}
	ret = blocking_notifier_chain_register(&g_mca_event_bnh[type], nb);
out:
	srcu_read_unlock(&mca_event_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(mca_event_block_notify_register);

int mca_event_block_notify_unregister(unsigned int type,
				      struct notifier_block *nb)
{
	/* Static heads remain valid after the event context is unpublished. */
	if (!smp_load_acquire(&mca_event_heads_ready))
		return -1;

	if (type >= MCA_EVENT_TYPE_END)
		return 0;

	if (!nb)
		return 0;

	return blocking_notifier_chain_unregister(&g_mca_event_bnh[type], nb);
}
EXPORT_SYMBOL(mca_event_block_notify_unregister);

static void mca_event_block_notify_srcu_locked(struct mca_event_dev *l_dev,
					       unsigned int type, unsigned long event, void *data)
{
	if (type >= MCA_EVENT_TYPE_END || !l_dev)
		return;

	/* make sure notfiy seq */
	mutex_lock(&l_dev->block_notify_mutex);
	pr_info("receive blocking event type=%u event=%lu\n", type, event);
	blocking_notifier_call_chain(&g_mca_event_bnh[type], event, data);
	mutex_unlock(&l_dev->block_notify_mutex);
}

void mca_event_block_notify(unsigned int type, unsigned long event, void *data)
{
	struct mca_event_dev *l_dev;
	int idx;

	idx = srcu_read_lock(&mca_event_srcu);
	l_dev = srcu_dereference(g_mca_event_dev, &mca_event_srcu);
	if (l_dev)
		mca_event_block_notify_srcu_locked(l_dev, type, event, data);
	srcu_read_unlock(&mca_event_srcu, idx);
}
EXPORT_SYMBOL(mca_event_block_notify);

static void mca_event_report_uevent_srcu_locked(struct mca_event_dev *l_dev,
						const struct mca_event_notify_data *n_data)
{
	char uevent_buf[MCA_EVENT_NOTIFY_SIZE] = { 0 };
	char *envp[2] = { uevent_buf, NULL };
	int ret;

	if (!l_dev || !l_dev->sysfs_ne) {
		pr_err("l_dev or sysfs_ne is null\n");
		return;
	}

	if (!n_data || !n_data->event) {
		pr_err("n_data or event is null\n");
		return;
	}

	if (n_data->event_len < 0 || n_data->event_len >= MCA_EVENT_NOTIFY_SIZE) {
		pr_err("event_len is invalid\n");
		return;
	}

	memcpy(uevent_buf, n_data->event, n_data->event_len);
	pr_info("receive uevent_buf %d,%s\n", n_data->event_len, uevent_buf);

	ret = kobject_uevent_env(l_dev->sysfs_ne, KOBJ_CHANGE, envp);
	if (ret < 0)
		pr_err("notify uevent fail, ret=%d\n", ret);
}

void mca_event_report_uevent(const struct mca_event_notify_data *n_data)
{
	struct mca_event_dev *l_dev;
	int idx;

	idx = srcu_read_lock(&mca_event_srcu);
	l_dev = srcu_dereference(g_mca_event_dev, &mca_event_srcu);
	if (l_dev)
		mca_event_report_uevent_srcu_locked(l_dev, n_data);
	srcu_read_unlock(&mca_event_srcu, idx);
}
EXPORT_SYMBOL(mca_event_report_uevent);

static void mca_event_report_multiple_uevent_srcu_locked(struct mca_event_dev *l_dev,
							 const struct mca_event_notify_data *n_data,
							 unsigned int num)
{
	char *uevent_buf = NULL;
	char **envp = NULL;
	int ret, i;

	if (!l_dev || !l_dev->sysfs_ne) {
		pr_err("l_dev or sysfs_ne is null\n");
		return;
	}

	if (!n_data || (int)num < 1) {
		pr_err("n_data or num is invalid\n");
		return;
	}

	uevent_buf = kcalloc(num, MCA_EVENT_NOTIFY_SIZE, GFP_KERNEL);
	if (!uevent_buf)
		return;

	envp = kcalloc((size_t)num + 1, sizeof(*envp), GFP_KERNEL);
	if (!envp) {
		kfree(uevent_buf);
		return;
	}

	for (i = 0; i < (int)num; i++) {
		if (!n_data[i].event) {
			pr_err("event is null\n");
			goto out;
		}

		if (n_data[i].event_len < 0 ||
		    n_data[i].event_len >= MCA_EVENT_NOTIFY_SIZE) {
			pr_err("event_len is invalid\n");
			goto out;
		}

		memcpy(uevent_buf + i * MCA_EVENT_NOTIFY_SIZE, n_data[i].event,
		       n_data[i].event_len);
		pr_info("receive uevent_buf %d,%d,%s\n", i, n_data[i].event_len,
			uevent_buf + i * MCA_EVENT_NOTIFY_SIZE);
		envp[i] = uevent_buf + i * MCA_EVENT_NOTIFY_SIZE;
	}
	envp[num] = NULL;

	ret = kobject_uevent_env(l_dev->sysfs_ne, KOBJ_CHANGE, envp);
	if (ret < 0)
		pr_err("notify uevent fail, ret=%d\n", ret);

out:
	kfree(uevent_buf);
	kfree(envp);
}

void mca_event_report_multiple_uevent(const struct mca_event_notify_data *n_data,
				      unsigned int num)
{
	struct mca_event_dev *l_dev;
	int idx;

	idx = srcu_read_lock(&mca_event_srcu);
	l_dev = srcu_dereference(g_mca_event_dev, &mca_event_srcu);
	if (l_dev)
		mca_event_report_multiple_uevent_srcu_locked(l_dev, n_data, num);
	srcu_read_unlock(&mca_event_srcu, idx);
}
EXPORT_SYMBOL(mca_event_report_multiple_uevent);

#if defined(CONFIG_SYSFS)
static ssize_t mca_event_sysfs_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count);

static struct mca_sysfs_attr_info mca_event_sysfs_field_tbl[] = {
	mca_sysfs_attr_wo(mca_event_sysfs, 0220, MCA_EVENT_SYSFS_TRIGGER,
			  trigger),
};

#define MCA_EVENT_SYSFS_ATTRS_SIZE ARRAY_SIZE(mca_event_sysfs_field_tbl)

static struct attribute *mca_event_sysfs_attrs[MCA_EVENT_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group mca_event_sysfs_attr_group = {
	.attrs = mca_event_sysfs_attrs,
};

static ssize_t mca_event_sysfs_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *info = NULL;
	struct mca_event_notify_data n_data;

	if (!rcu_access_pointer(g_mca_event_dev))
		return -1;

	info = mca_sysfs_lookup_attr(attr->attr.name, mca_event_sysfs_field_tbl,
				     MCA_EVENT_SYSFS_ATTRS_SIZE);
	if (!info)
		return -1;

	switch (info->sysfs_attr_name) {
	case MCA_EVENT_SYSFS_TRIGGER:
		if (count >= MCA_EVENT_WR_BUF_SIZE)
			return -1;

		n_data.event = buf;
		n_data.event_len = count;
		mca_event_report_uevent(&n_data);
		break;
	default:
		break;
	}

	return count;
}

static struct device *mca_event_sysfs_create_group(void)
{
	mca_sysfs_init_attrs(mca_event_sysfs_attrs, mca_event_sysfs_field_tbl,
			     MCA_EVENT_SYSFS_ATTRS_SIZE);
	return mca_sysfs_create_group("xm_power", "mca_event",
				      &mca_event_sysfs_attr_group);
}

static void mca_event_sysfs_remove_group(struct device *dev)
{
	mca_sysfs_remove_group("xm_power", dev, &mca_event_sysfs_attr_group);
}
#else
static inline struct device *mca_event_sysfs_create_group(void)
{
	return NULL;
}

static inline void mca_event_sysfs_remove_group(struct device *dev)
{
}
#endif /* CONFIG_SYSFS */

static void mca_event_block_notify_init(void)
{
	int i;

	/* Pair with publication below; never reinitialize live notifier heads. */
	if (smp_load_acquire(&mca_event_heads_ready))
		return;
	for (i = 0; i < MCA_EVENT_TYPE_END; i++)
		BLOCKING_INIT_NOTIFIER_HEAD(&g_mca_event_bnh[i]);
	/* Unregister's acquire must observe initialized rwsems and lists. */
	smp_store_release(&mca_event_heads_ready, true);
}

static int __init mca_event_init(void)
{
	struct mca_event_dev *l_dev;
	int ret = 0;

	mutex_lock(&mca_event_lifecycle_lock);
	if (rcu_access_pointer(g_mca_event_dev)) {
		ret = -EBUSY;
		goto out;
	}
	l_dev = kzalloc(sizeof(*l_dev), GFP_KERNEL);
	if (!l_dev) {
		ret = -ENOMEM;
		goto out;
	}
	mca_event_block_notify_init();
	mutex_init(&l_dev->block_notify_mutex);
	l_dev->dev = mca_event_sysfs_create_group();
	if (l_dev->dev) {
		get_device(l_dev->dev);
		l_dev->sysfs_ne = &l_dev->dev->kobj;
	}
	rcu_assign_pointer(g_mca_event_dev, l_dev);
out:
	mutex_unlock(&mca_event_lifecycle_lock);
	return ret;
}

static void __exit mca_event_exit(void)
{
	struct mca_event_dev *l_dev;

	mutex_lock(&mca_event_lifecycle_lock);
	l_dev = rcu_dereference_protected(g_mca_event_dev,
					  lockdep_is_held(&mca_event_lifecycle_lock));
	if (l_dev) {
		rcu_assign_pointer(g_mca_event_dev, NULL);
		synchronize_srcu(&mca_event_srcu);
		mca_event_sysfs_remove_group(l_dev->dev);
		if (l_dev->dev)
			put_device(l_dev->dev);
		kfree(l_dev);
	}
	mutex_unlock(&mca_event_lifecycle_lock);
}

module_init(mca_event_init);
module_exit(mca_event_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("mca event driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
