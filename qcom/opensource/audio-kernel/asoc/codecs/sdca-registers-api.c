// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved.
 */
#include <asoc/sdca-registers-api.h>
#include <linux/component.h>
#include <linux/seq_file.h>

#define RW_BUF_LEN    (20)
#define SDCA_REG_BASE    (0x40000000)
#define BYTES_PER_LINE   (20)

static ssize_t codec_debug_address_read(struct file *file, char __user *ubuf,
				size_t count, loff_t *ppos)
{
	char buf[RW_BUF_LEN];
	struct sdca_regdump_info *regdump_info = NULL;
	struct snd_soc_component *component = NULL;

	if (!count || !file || !ppos || !ubuf)
		return -EINVAL;

	regdump_info = file->private_data;
	if (!regdump_info)
		return -EINVAL;

	component = regdump_info->component;
	if (!component)
		return -EINVAL;

	if (*ppos < 0)
		return -EINVAL;

	snprintf(buf, sizeof(buf), "0x%x\n", regdump_info->reg_address);
	return simple_read_from_buffer(ubuf, count, ppos, buf,
						strlen(buf));
}

static ssize_t codec_debug_address_write(struct file *file,
	const char __user *ubuf, size_t cnt, loff_t *ppos)
{
	char buf[RW_BUF_LEN];
	int rc = 0, ret = 0;
	struct sdca_regdump_info *regdump_info = NULL;
	struct snd_soc_component *component = NULL;

	if (!file || !ppos || !ubuf)
		return -EINVAL;

	regdump_info = file->private_data;
	if (!regdump_info)
		return -EINVAL;

	component = regdump_info->component;
	if (!component)
		return -EINVAL;

	if (cnt > sizeof(buf) - 1)
		return -EINVAL;

	rc = copy_from_user(buf, ubuf, cnt);
	if (rc)
		return -EFAULT;

	buf[cnt] = '\0';
	ret = kstrtouint(buf, 0, &regdump_info->reg_address);
	if (ret) {
		dev_dbg(component->dev, "%s: convert data string failed\n", __func__);
		return -EINVAL;
	}
	return cnt;
}

static ssize_t codec_debug_data_read(struct file *file, char __user *ubuf,
				size_t count, loff_t *ppos)
{
	char buf[RW_BUF_LEN];
	struct sdca_regdump_info *regdump_info = NULL;
	struct snd_soc_component *component = NULL;
	int reg_val = 0;

	if (!count || !file || !ppos || !ubuf)
		return -EINVAL;

	regdump_info = file->private_data;
	if (!regdump_info)
		return -EINVAL;

	component = regdump_info->component;
	if (!component)
		return -EINVAL;

	if (*ppos < 0)
		return -EINVAL;

	if (READ_ONCE(regdump_info->reg_address) > SDCA_REG_BASE) {
		reg_val = snd_soc_component_read(component, regdump_info->reg_address);
	} else {
		pr_err("%s: invalid reg_address\n", __func__);
		return -EINVAL;
	}

	snprintf(buf, sizeof(buf), "0x%.8x: 0x%.2x\n", regdump_info->reg_address, reg_val);
	return simple_read_from_buffer(ubuf, count, ppos, buf,
						strlen(buf));
}

static ssize_t codec_debug_data_write(struct file *file,
	const char __user *ubuf, size_t cnt, loff_t *ppos)
{
	char buf[RW_BUF_LEN];
	struct sdca_regdump_info *regdump_info = NULL;
	struct snd_soc_component *component = NULL;
	unsigned int data = 0;
	int rc = 0, ret = 0;

	regdump_info = file->private_data;
	if (!regdump_info)
		return -EINVAL;

	component = regdump_info->component;
	if (!component)
		return -EINVAL;


	if (cnt > sizeof(buf) - 1)
		return -EINVAL;

	rc = copy_from_user(buf, ubuf, cnt);
	if (rc)
		return -EFAULT;

	buf[cnt] = '\0';
	ret = kstrtouint(buf, 0, &data);
	if (ret) {
		dev_dbg(component->dev, "%ss: convert data string failed\n", __func__);
		return -EINVAL;
	}

	if (READ_ONCE(regdump_info->reg_address) > SDCA_REG_BASE) {
		snd_soc_component_update_bits(component, regdump_info->reg_address,
			0xFF, data);
	} else {
		pr_err("%s: the reg isn't in the range\n", __func__);
		return -EINVAL;
	}

	return cnt;
}

static int codec_debug_registers_show(struct seq_file *seq, void *unused)
{
	struct sdca_regdump_info *info = seq->private;
	unsigned int val;
	int i;

	if (!info || !info->component || !info->reg_array)
		return -EINVAL;
	for (i = 0; i < info->reg_num; i++) {
		val = snd_soc_component_read(info->component, info->reg_array[i]);
		seq_printf(seq, "0x%.8x: 0x%.2x\n", info->reg_array[i], val & 0xff);
	}
	return 0;
}

static int codec_debug_registers_open(struct inode *inode, struct file *file)
{
	return single_open(file, codec_debug_registers_show, inode->i_private);
}

static const struct file_operations codec_debug_address_ops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = codec_debug_address_read,
	.write = codec_debug_address_write,
};

static const struct file_operations codec_debug_data_ops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = codec_debug_data_read,
	.write = codec_debug_data_write,
};

static const struct file_operations codec_debug_registers_ops = {
	.owner = THIS_MODULE,
	.open = codec_debug_registers_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

void sdca_devices_debugfs_dentry_create(
		struct sdca_debugfs_info *debugfs_info,
		struct sdca_regdump_info *regdump_info)
{
	struct snd_soc_component *component;

	if (!debugfs_info || !regdump_info || !regdump_info->component)
		return;
	component = regdump_info->component;
	debugfs_info->sdca_dentry = debugfs_create_dir(
					dev_name(component->dev), 0);
	if (!IS_ERR_OR_NULL(debugfs_info->sdca_dentry)) {
		debugfs_info->address =
				debugfs_create_file("address",
				0600,
				debugfs_info->sdca_dentry,
				(void *) regdump_info,
				&codec_debug_address_ops);
		if (IS_ERR(debugfs_info->address))
			pr_err("%s: debugfs_create_file address failed\n", __func__);

		debugfs_info->data =
				debugfs_create_file("data",
				0600,
				debugfs_info->sdca_dentry,
				(void *) regdump_info,
				&codec_debug_data_ops);
		if (IS_ERR(debugfs_info->data))
			pr_err("%s: debugfs_create_file data failed\n", __func__);

		debugfs_info->registers =
				debugfs_create_file("registers",
				S_IFREG | 0444,
				debugfs_info->sdca_dentry,
				(void *) regdump_info,
				&codec_debug_registers_ops);
		if (IS_ERR(debugfs_info->registers))
			pr_err("%s: debugfs_create_file registers failed\n", __func__);

	}
	dev_info(component->dev, "%s: create files success\n", __func__);

}
EXPORT_SYMBOL_GPL(sdca_devices_debugfs_dentry_create);

void sdca_devices_debugfs_dentry_remove(struct sdca_debugfs_info *debugfs_info)
{
	if (debugfs_info) {
		debugfs_remove_recursive(debugfs_info->sdca_dentry);
		debugfs_info->sdca_dentry = NULL;
	}
}
EXPORT_SYMBOL_GPL(sdca_devices_debugfs_dentry_remove);

MODULE_LICENSE("GPL");
