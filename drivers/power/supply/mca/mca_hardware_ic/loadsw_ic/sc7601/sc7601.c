// SPDX-License-Identifier: GPL-2.0
/*
 * sc7601.c
 *
 * Southchip SC7601 load switch driver
 */

#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>
#include <mca/common/mca_log.h>
#include <mca/common/mca_parse_dts.h>
#include <mca/common/mca_sysfs.h>
#include <mca/platform/platform_loadsw_class.h>

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "sc7601_ic"
#endif

#define SC7601_REG_IBAT_LIMIT		0x01
#define SC7601_REG_CTRL2		0x02
#define SC7601_REG_CTRL3		0x03
#define SC7601_REG_CTRL4		0x04
#define SC7601_REG_PRECHG_VFC		0x06
#define SC7601_REG_BAT_OVP		0x08

#define SC7601_REG04_ENABLE_MASK	BIT(7)
#define SC7601_REG04_LP_MODE_MASK	BIT(6)
#define SC7601_REG04_LP_MODE_SHIFT	6

#define SC7601_REG06_PRECHG_MASK	GENMASK(7, 4)
#define SC7601_REG06_PRECHG_SHIFT	4
#define SC7601_REG06_VFC_MASK		GENMASK(3, 0)

#define SC7601_REG08_BAT_OVP_MASK	GENMASK(6, 2)
#define SC7601_REG08_BAT_OVP_SHIFT	2

#define SC7601_IBAT_BASE_MA		50
#define SC7601_IBAT_STEP_MA		50
#define SC7601_BAT_OVP_BASE_MV		4000
#define SC7601_BAT_OVP_STEP_MV		50
#define SC7601_PRECHG_BASE_MA		50
#define SC7601_PRECHG_STEP_MA		50
#define SC7601_VFC_BASE_MV		2800
#define SC7601_VFC_STEP_MV		50

#define SC7601_MAX_REG_COUNT		0x20

enum sc7601_debug_attr {
	LS_DEBUG_PROP_ADDRESS = 0,
	LS_DEBUG_PROP_COUNT,
	LS_DEBUG_PROP_DATA,
};

static const u32 sc760x_reg_list[] = {
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
	0x15,
};

static struct {
	int address;
	int count;
} reg_info;

struct sc7601_chip {
	struct i2c_client *client;
	struct device *dev;
	unsigned int role;
	u32 bat_ovp_mv;
	u32 pre_chg_ma;
	u32 vfc_chg_mv;
	u32 limit_chg_ma;
	bool present;
	char name[8];
};

static int ls_read_byte(struct sc7601_chip *chip, u8 reg, u8 *val)
{
	int ret = i2c_smbus_read_byte_data(chip->client, reg);

	if (ret < 0) {
		mca_log_err("i2c read fail: reg 0x%02X, err=%d\n", reg, ret);
		*val = 0;
		return ret;
	}
	*val = (u8)ret;
	return 0;
}

static int ls_write_byte(struct sc7601_chip *chip, u8 reg, u8 val)
{
	int ret = i2c_smbus_write_byte_data(chip->client, reg, val);

	if (ret < 0) {
		mca_log_err("i2c write fail: reg 0x%02X, err=%d\n", reg, ret);
		return ret;
	}
	return 0;
}

static int ls_update_bits(struct sc7601_chip *chip, u8 reg, u8 mask, u8 val)
{
	u8 tmp = 0;

	ls_read_byte(chip, reg, &tmp);
	tmp = (tmp & ~mask) | (val & mask);
	return ls_write_byte(chip, reg, tmp);
}

static int sc760x_set_lowpower_mode(struct sc7601_chip *chip, bool mode)
{
	u8 reg_val = 0;
	int ret;

	ls_update_bits(chip, SC7601_REG_CTRL4, SC7601_REG04_LP_MODE_MASK,
		       mode ? SC7601_REG04_LP_MODE_MASK : 0);
	ret = ls_read_byte(chip, SC7601_REG_CTRL4, &reg_val);
	mca_log_info("%s read reg: 0x%02x, data 0x%02x\n",
		     chip->name, SC7601_REG_CTRL4, reg_val);
	return ret;
}

static int ops_loadsw_get_present(bool *present, void *data)
{
	struct sc7601_chip *chip = data;
	u8 val = 0;
	int ret = 0, retry;

	for (retry = 0; retry < 3; retry++) {
		ret = ls_read_byte(chip, SC7601_REG_CTRL3, &val);
		if (!ret)
			break;
		chip->present = false;
	}

	chip->present = (ret == 0);
	*present = chip->present;
	return ret;
}

static int ops_loadsw_get_ibat_limit(int *ibat_limit, void *data)
{
	struct sc7601_chip *chip = data;
	u8 val = 0;
	int ret;

	ret = ls_read_byte(chip, SC7601_REG_IBAT_LIMIT, &val);
	if (ret < 0) {
		*ibat_limit = SC7601_IBAT_BASE_MA;
		return ret;
	}

	*ibat_limit = val * SC7601_IBAT_STEP_MA + SC7601_IBAT_BASE_MA;
	return 0;
}

static int ops_loadsw_set_ibat_limit(int val, void *data)
{
	struct sc7601_chip *chip = data;
	u8 reg_val;
	int ret;

	if (val < SC7601_IBAT_BASE_MA)
		val = SC7601_IBAT_BASE_MA;
	reg_val = (u8)((val - SC7601_IBAT_BASE_MA) / SC7601_IBAT_STEP_MA);

	ret = ls_write_byte(chip, SC7601_REG_IBAT_LIMIT, reg_val);
	if (ret < 0)
		mca_log_err("%s failed set ibat limit\n", chip->name);
	return ret;
}

static int ops_loadsw_set_lowpower_mode(bool mode, void *data)
{
	struct sc7601_chip *chip = data;
	int ret;

	ret = sc760x_set_lowpower_mode(chip, mode);
	if (ret < 0)
		mca_log_err("%s failed set lowpower mode\n", chip->name);
	return ret;
}

static int ops_loadsw_get_lowpower_mode(bool *mode, void *data)
{
	struct sc7601_chip *chip = data;
	u8 val = 0;
	int ret;

	ret = ls_read_byte(chip, SC7601_REG_CTRL4, &val);
	if (ret < 0) {
		*mode = false;
		return ret;
	}

	*mode = !!(val & SC7601_REG04_LP_MODE_MASK);
	return 0;
}

static struct platform_class_loadsw_ops sc7601_loadsw_ops = {
	.loadsw_get_present = ops_loadsw_get_present,
	.loadsw_get_ibat_limit = ops_loadsw_get_ibat_limit,
	.loadsw_set_ibat_limit = ops_loadsw_set_ibat_limit,
	.loadsw_set_lowpower_mode = ops_loadsw_set_lowpower_mode,
	.loadsw_get_lowpower_mode = ops_loadsw_get_lowpower_mode,
};

static void sc760x_dev_dump(struct sc7601_chip *chip)
{
	u8 regs[ARRAY_SIZE(sc760x_reg_list)] = { 0 };
	char buf[256] = { 0 };
	int i, len = 0;

	for (i = 0; i < ARRAY_SIZE(sc760x_reg_list); i++) {
		ls_read_byte(chip, sc760x_reg_list[i], &regs[i]);
		len += scnprintf(buf + strlen(buf), sizeof(buf) - len,
				 "[0x%02X]=0x%02X,", sc760x_reg_list[i], regs[i]);
		if (i == ARRAY_SIZE(sc760x_reg_list) - 1 || ((i + 1) & 0x7) == 0) {
			mca_log_info("%s %s\n", chip->name, buf);
			memset(buf, 0, sizeof(buf));
			len = 0;
		}
	}
}

static ssize_t ls_debugfs_show(void *priv_data, char *buf)
{
	struct mca_debugfs_attr_data *attr_data = priv_data;
	struct mca_debugfs_attr_info *attr_info;
	struct sc7601_chip *chip;
	char tmp[600] = { 0 };
	int i;
	u8 val = 0;
	ssize_t count = 0;

	if (!attr_data || !attr_data->private || !attr_data->attr_info) {
		mca_log_err("null pointer show\n");
		return 0;
	}

	attr_info = attr_data->attr_info;
	chip = attr_data->private;

	switch (attr_info->debugfs_attr_name) {
	case LS_DEBUG_PROP_ADDRESS:
		return scnprintf(buf, PAGE_SIZE, "%02x\n", reg_info.address);
	case LS_DEBUG_PROP_COUNT:
		return scnprintf(buf, PAGE_SIZE, "%x\n", reg_info.count);
	case LS_DEBUG_PROP_DATA:
		for (i = 0; i < reg_info.count && count < PAGE_SIZE - 1; i++) {
			val = 0;
			ls_read_byte(chip, reg_info.address + i, &val);
			count += scnprintf(tmp, sizeof(tmp), "%02x: %02x\n",
					   reg_info.address + i, val);
			strlcat(buf, tmp, PAGE_SIZE);
		}
		return count;
	default:
		return 0;
	}
}

static ssize_t ls_debugfs_store(void *priv_data, const char *buf, size_t count)
{
	struct mca_debugfs_attr_data *attr_data = priv_data;
	struct mca_debugfs_attr_info *attr_info;
	struct sc7601_chip *chip;
	int val = 0;

	if (!attr_data || !attr_data->private || !attr_data->attr_info) {
		mca_log_err("null pointer store\n");
		return count;
	}

	attr_info = attr_data->attr_info;
	chip = attr_data->private;

	if (kstrtoint(buf, 16, &val))
		return -EINVAL;

	switch (attr_info->debugfs_attr_name) {
	case LS_DEBUG_PROP_ADDRESS:
		reg_info.address = val;
		break;
	case LS_DEBUG_PROP_COUNT:
		reg_info.count = clamp(val, 1, SC7601_MAX_REG_COUNT);
		break;
	case LS_DEBUG_PROP_DATA:
		ls_write_byte(chip, reg_info.address, (u8)val);
		break;
	default:
		break;
	}

	return count;
}

static struct mca_debugfs_attr_info ls_debugfs_field_tbl[] = {
	mca_debugfs_attr(ls_debugfs, 0664, LS_DEBUG_PROP_ADDRESS, address),
	mca_debugfs_attr(ls_debugfs, 0664, LS_DEBUG_PROP_COUNT, count),
	mca_debugfs_attr(ls_debugfs, 0600, LS_DEBUG_PROP_DATA, data),
};

static int sc7601_init_device(struct sc7601_chip *chip)
{
	u8 reg_val;
	int val;

	ls_update_bits(chip, SC7601_REG_CTRL4, SC7601_REG04_ENABLE_MASK,
		       SC7601_REG04_ENABLE_MASK);

	val = max_t(int, chip->limit_chg_ma, SC7601_IBAT_BASE_MA);
	reg_val = (u8)((val - SC7601_IBAT_BASE_MA) / SC7601_IBAT_STEP_MA);
	ls_write_byte(chip, SC7601_REG_IBAT_LIMIT, reg_val);

	ls_write_byte(chip, SC7601_REG_CTRL2, 0x0b);
	ls_write_byte(chip, SC7601_REG_CTRL3, 0x90);

	sc760x_set_lowpower_mode(chip, true);

	val = max_t(int, chip->bat_ovp_mv, SC7601_BAT_OVP_BASE_MV);
	reg_val = (u8)(((val - SC7601_BAT_OVP_BASE_MV) / SC7601_BAT_OVP_STEP_MV)
		       << SC7601_REG08_BAT_OVP_SHIFT);
	ls_update_bits(chip, SC7601_REG_BAT_OVP, SC7601_REG08_BAT_OVP_MASK,
		       reg_val);

	val = max_t(int, chip->pre_chg_ma, SC7601_PRECHG_BASE_MA);
	reg_val = (u8)(((val - SC7601_PRECHG_BASE_MA) / SC7601_PRECHG_STEP_MA)
		       << SC7601_REG06_PRECHG_SHIFT);
	ls_update_bits(chip, SC7601_REG_PRECHG_VFC, SC7601_REG06_PRECHG_MASK,
		       reg_val);

	val = max_t(int, chip->vfc_chg_mv, SC7601_VFC_BASE_MV);
	reg_val = (u8)((val - SC7601_VFC_BASE_MV) / SC7601_VFC_STEP_MV);
	ls_update_bits(chip, SC7601_REG_PRECHG_VFC, SC7601_REG06_VFC_MASK,
		       reg_val);

	mca_log_err("%s success to init load switch device\n", chip->name);
	sc760x_dev_dump(chip);
	return 0;
}

static int sc7601_probe(struct i2c_client *client)
{
	struct sc7601_chip *chip;
	struct device_node *np = client->dev.of_node;
	int ret;

	if (!np) {
		mca_log_err("device tree info missing\n");
		mca_log_err("failed to parse DTS\n");
		return -ENODEV;
	}

	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->client = client;
	chip->dev = &client->dev;
	i2c_set_clientdata(client, chip);

	mca_parse_dts_u32(np, "ic_role", &chip->role, LOADSW_ROLE_MASTER);
	if (chip->role == LOADSW_ROLE_SLAVE)
		strscpy(chip->name, "[1]", sizeof(chip->name));
	else
		strscpy(chip->name, "[0]", sizeof(chip->name));

	mca_parse_dts_u32(np, "bat-ovp-threshold", &chip->bat_ovp_mv, 5500);
	mca_parse_dts_u32(np, "pre-chg-curr", &chip->pre_chg_ma, 100);
	mca_parse_dts_u32(np, "vfc-chg-volt", &chip->vfc_chg_mv, 3100);
	mca_parse_dts_u32(np, "limit-chg-curr", &chip->limit_chg_ma, 7000);

	mca_log_info("%s bat-ovp:%u, prechg:%u, vfcchg:%u\n",
		     chip->name, chip->bat_ovp_mv, chip->pre_chg_ma,
		     chip->vfc_chg_mv);

	ls_update_bits(chip, SC7601_REG_CTRL4, SC7601_REG04_ENABLE_MASK,
		       SC7601_REG04_ENABLE_MASK);

	ret = platform_class_loadsw_register_ops(chip->role, &sc7601_loadsw_ops,
						 chip);
	if (ret < 0) {
		mca_log_err("%s register loadsw ops failed %d\n", chip->name, ret);
		return ret;
	}

	sc7601_init_device(chip);
	chip->present = true;

	reg_info.address = 0;
	reg_info.count = 1;
	mca_debugfs_create_group("sc760x", ls_debugfs_field_tbl,
				 ARRAY_SIZE(ls_debugfs_field_tbl), chip);

	mca_log_err("%s probe success %d\n", chip->name, 0);
	return 0;
}

static void sc_loadswitch_remove(struct i2c_client *client)
{
}

static void sc_loadswitch_shutdown(struct i2c_client *client)
{
	mca_log_info("sc load switch driver shutdown!\n");
}

static int sc_loadswitch_suspend(struct device *dev)
{
	mca_log_info("suspend\n");
	return 0;
}

static int sc_loadswitch_resume(struct device *dev)
{
	mca_log_info("resume\n");
	return 0;
}

static const struct dev_pm_ops sc_loadswitch_pm_ops = {
	.suspend = sc_loadswitch_suspend,
	.resume = sc_loadswitch_resume,
};

static const struct of_device_id sc7601_of_match_device_table[] = {
	{ .compatible = "sc7601" },
	{ },
};
MODULE_DEVICE_TABLE(of, sc7601_of_match_device_table);

static struct i2c_driver sc_loadswitch_driver = {
	.driver = {
		.name = "sc7601",
		.owner = THIS_MODULE,
		.of_match_table = sc7601_of_match_device_table,
		.pm = &sc_loadswitch_pm_ops,
	},
	.probe = sc7601_probe,
	.remove = sc_loadswitch_remove,
	.shutdown = sc_loadswitch_shutdown,
};
module_i2c_driver(sc_loadswitch_driver);

MODULE_DESCRIPTION("SC sc7601 Driver");
MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("yinshunan <yinshunan@xiaomi.com>");
