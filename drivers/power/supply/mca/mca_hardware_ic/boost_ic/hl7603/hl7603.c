// SPDX-License-Identifier: GPL-2.0
/*
 * hl7603.c
 *
 * boost bypass ic driver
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
#include <mca/common/mca_log.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_parse_dts.h>
#include <mca/common/mca_sysfs.h>
#include <mca/common/mca_panel.h>
#include <linux/string.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/i2c.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include "inc/hl7603.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "boost_hl7603"
#endif

#define VOUT_THRSHOLD_DEFAULT 3400

static int hl7603_set_voltage_threshold(struct boost_bypass_dev *info,
					u32 vout_threshold);

#ifdef CONFIG_DEBUG_FS
static int boost_debugfs_show(struct seq_file *seq, void *unused)
{
	struct boost_bypass_dev *info = seq->private;
	int ret = i2c_smbus_read_byte_data(info->client, VOUT_REG);

	if (ret < 0)
		return ret;
	seq_printf(seq, "%x\n", ret);
	return 0;
}

static int boost_debugfs_open(struct inode *inode, struct file *file)
{
	return single_open(file, boost_debugfs_show, inode->i_private);
}

static ssize_t boost_debugfs_write(struct file *file, const char __user *buf,
				   size_t count, loff_t *ppos)
{
	struct boost_bypass_dev *info =
		((struct seq_file *)file->private_data)->private;
	char value[32];
	int voltage, ret;

	if (!count || count >= sizeof(value))
		return -EINVAL;
	if (copy_from_user(value, buf, count))
		return -EFAULT;
	value[count] = '\0';
	if (kstrtoint(value, 10, &voltage))
		return -EINVAL;
	ret = hl7603_set_voltage_threshold(info, voltage);
	return ret < 0 ? ret : count;
}

static const struct file_operations boost_debugfs_fops = {
	.owner = THIS_MODULE,
	.open = boost_debugfs_open,
	.read = seq_read,
	.write = boost_debugfs_write,
	.llseek = seq_lseek,
	.release = single_release,
};

static void hl7603_debugfs_remove(struct boost_bypass_dev *info)
{
	debugfs_remove(info->debug_file);
	dput(info->debug_file);
	debugfs_remove(info->debug_dir);
	dput(info->debug_dir);
}

static void hl7603_debugfs_create(struct boost_bypass_dev *info)
{
	struct dentry *root, *dir, *file;

	root = debugfs_lookup("charger_debug", NULL);
	if (!root)
		return;
	dir = debugfs_lookup("hl7603", root);
	if (!dir) {
		dir = debugfs_create_dir("hl7603", root);
		if (IS_ERR_OR_NULL(dir))
			goto put_root;
		info->debug_dir = dget(dir);
	} else {
		/* Do not remove a directory owned by another registration. */
		file = debugfs_lookup("vout", dir);
		if (file) {
			dput(file);
			dput(dir);
			goto put_root;
		}
	}
	file = debugfs_create_file("vout", 0664, dir, info,
				   &boost_debugfs_fops);
	if (!IS_ERR_OR_NULL(file))
		info->debug_file = dget(file);
	if (!info->debug_dir)
		dput(dir);
put_root:
	dput(root);
}
#else
static void hl7603_debugfs_create(struct boost_bypass_dev *info) { }
static void hl7603_debugfs_remove(struct boost_bypass_dev *info) { }
#endif

static int hl7603_parse_dt(struct boost_bypass_dev *info)
{
	struct device_node *np = info->dev->of_node;

	if (!np) {
		mca_log_err("device tree info missing\n");
		return -1;
	}
	mca_parse_dts_u32(np, "vout_threshold", &(info->vout_threshold),
			  VOUT_THRSHOLD_DEFAULT);
	info->suport_hbm = of_property_read_bool(np, "support_hbm");
	if (info->suport_hbm)
		mca_parse_dts_u32(np, "hbm_vout_threshold",
				  &(info->hbm_vout_threshold),
				  VOUT_THRSHOLD_DEFAULT);

	return 0;
}

static int hl7603_set_voltage_threshold(struct boost_bypass_dev *info,
					u32 vout_threshold)
{
	int val, ret;

	if ((vout_threshold > VOUT_REG_MAX) || vout_threshold < VOUT_REG_BASE) {
		mca_log_err("vout_threshold no valid %d", info->vout_threshold);
		return -EINVAL;
	}
	val = (vout_threshold - VOUT_REG_BASE) / VOUT_REG_STEP;

	ret = i2c_smbus_write_byte_data(info->client, VOUT_REG, val);
	if (ret < 0) {
		mca_log_err("i2c read reg 0x%02X faild\n", VOUT_REG);
		return ret;
	}
	val = i2c_smbus_read_byte_data(info->client, VOUT_REG);
	if (val < 0)
		return val;
	mca_log_info("i2c read reg [0x%02X]=[%d]\n", VOUT_REG, val);

	return ret;
}

static int hl7603_panel_notifier_cb(struct notifier_block *nb,
				    unsigned long event, void *val)
{
	struct boost_bypass_dev *info =
		container_of(nb, struct boost_bypass_dev, panel_nb);

	switch (event) {
	case MCA_EVENT_PANEL_HBM_STATE_CHANGE:
		if (info->suport_hbm && val)
			hl7603_set_voltage_threshold(
				info, *(int *)val ? info->hbm_vout_threshold :
						    info->vout_threshold);
		break;
	default:
		break;
	}

	return NOTIFY_DONE;
}

static int hl7603_probe(struct i2c_client *client)
{
	int ret;
	struct boost_bypass_dev *info;

	mca_log_info("%s start probe\n", __func__);
	info = devm_kzalloc(&client->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->client = client;
	info->dev = &client->dev;
	i2c_set_clientdata(client, info);
	ret = hl7603_parse_dt(info);
	if (ret)
		return ret;
	ret = hl7603_set_voltage_threshold(info, info->vout_threshold);
	if (ret) {
		mca_log_err("failed to init hl7603\n");
		return ret;
	}
	info->panel_nb.notifier_call = hl7603_panel_notifier_cb;
	ret = mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL,
					      &info->panel_nb);
	if (ret)
		return ret;
	hl7603_debugfs_create(info);

	mca_log_err("probe success\n");
	return 0;
}

static void hl7603_remove(struct i2c_client *client)
{
	struct boost_bypass_dev *info = i2c_get_clientdata(client);

	mca_event_block_notify_unregister(MCA_EVENT_TYPE_PANEL,
					  &info->panel_nb);
	hl7603_debugfs_remove(info);
	i2c_set_clientdata(client, NULL);
}

static const struct of_device_id hl7603_of_match[] = {
	{ .compatible = "hl7603" },
	{},
};

MODULE_DEVICE_TABLE(of, hl7603_of_match);

static struct i2c_driver hl7603_driver = {
	.driver = {
		.name = "hl7603_boost_bypass",
		.of_match_table = hl7603_of_match,
	},
	.probe = hl7603_probe,
	.remove = hl7603_remove,
};
module_i2c_driver(hl7603_driver);

MODULE_AUTHOR("lvxiaofeng <lvxiaofeng@xiaomi.com>");
MODULE_DESCRIPTION("hl7603 boot_bypass driver");
MODULE_LICENSE("GPL v2");
