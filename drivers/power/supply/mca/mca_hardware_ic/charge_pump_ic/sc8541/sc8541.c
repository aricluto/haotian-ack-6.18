// SPDX-License-Identifier: GPL-2.0
/*
 * sc8541.c
 *
 * Southchip SC8541 charge-pump IC driver
 *
 * Copyright (c) 2023-2025 Xiaomi Technologies Co., Ltd.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/i2c.h>
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/interrupt.h>
#include <linux/mutex.h>
#include <linux/pm_wakeup.h>
#include <linux/ratelimit.h>
#include <linux/workqueue.h>
#include <linux/version.h>

#include <mca/platform/platform_cp_class.h>
#include <mca/platform/platform_wireless_class.h>
#include <mca/common/mca_log.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_parse_dts.h>
#include <mca/common/mca_sysfs.h>
#include <mca/common/mca_charge_mievent.h>

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "cp_sc8541"
#endif

/* SC8541 Register Map */
#define SC8541_REG_00			0x00 /* VBAT_OVP */
#define SC8541_REG_01			0x01 /* VBAT_OVP_ALM */
#define SC8541_REG_02			0x02 /* IBAT_OCP */
#define SC8541_REG_03			0x03 /* IBAT_OCP_ALM */
#define SC8541_REG_05			0x05 /* IBUS_UCP / FORCE_VAC */
#define SC8541_REG_06			0x06 /* VBUS_OVP */
#define SC8541_REG_07			0x07 /* VBUS_OVP_ALM */
#define SC8541_REG_08			0x08 /* IBUS_OCP */
#define SC8541_REG_0A			0x0A /* PROTECTION */
#define SC8541_REG_0B			0x0B /* CTRL1 */
#define SC8541_REG_0C			0x0C /* CTRL2 */
#define SC8541_REG_0D			0x0D /* CTRL3 */
#define SC8541_REG_0E			0x0E /* VAC1_OVP / VAC2_OVP */
#define SC8541_REG_0F			0x0F /* CHG_CTRL */
#define SC8541_REG_10			0x10 /* WDT_CTRL */
#define SC8541_REG_11			0x11 /* UCP_DEGLITCH / CTRL */
#define SC8541_REG_12			0x12 /* VOUT_OVP */
#define SC8541_REG_13			0x13 /* INT_STAT1 */
#define SC8541_REG_14			0x14 /* INT_STAT2 */
#define SC8541_REG_15			0x15 /* INT_STAT3 */
#define SC8541_REG_16			0x16 /* INT_STAT4 */
#define SC8541_REG_17			0x17 /* INT_STAT5 */
#define SC8541_REG_18			0x18 /* INT_FLAG1 */
#define SC8541_REG_19			0x19 /* INT_FLAG2 */
#define SC8541_REG_1A			0x1A /* INT_FLAG3 */
#define SC8541_REG_1B			0x1B /* INT_FLAG4 */
#define SC8541_REG_1C			0x1C /* INT_FLAG5 */
#define SC8541_REG_20			0x20 /* MISC_CTRL */
#define SC8541_REG_21			0x21 /* VBUS_ERR_CTRL */
#define SC8541_REG_22			0x22 /* DEVICE_ID */
#define SC8541_REG_23			0x23 /* ADC_CTRL */
#define SC8541_REG_24			0x24 /* ADC_FN_DIS */
#define SC8541_REG_25			0x25 /* ADC_IBUS_H (base) */
#define SC8541_REG_40			0x40 /* ACDRV_CTRL */
#define SC8541_REG_41			0x41 /* REVCHG_CTRL */

#define SC8541_DEVICE_ID		0x41
#define SC8541_MAX_REG_COUNT		0x42
#define SC8541_SET_OVPGATE_COUNT	10
#define SC8541_INIT_RETRY_MAX		5

/* ADC channels */
enum sc8541_adc_channel {
	ADC_IBUS = 0,
	ADC_VBUS,
	ADC_VAC1,
	ADC_VAC2,
	ADC_VOUT,
	ADC_VBAT,
	ADC_IBAT,
	ADC_TSBUS,
	ADC_TSBAT,
	ADC_TDIE,
	ADC_MAX_NUM,
};

/* Debugfs attributes */
enum sc8541_debug_attr {
	CP_DEBUG_PROP_ADDRESS = 0,
	CP_DEBUG_PROP_COUNT,
	CP_DEBUG_PROP_DATA,
};

struct sc8541_cfg {
	int bat_ovp_th;
	int bat_ovp_alarm_th;
	int bus_ucp_fall_deglitch;
	u32 bus_ovp_th[2];
	u32 bus_ocp_th[2];
	u32 usb_ovp_th[2];
};

struct sc8541_device {
	struct device *dev;
	struct i2c_client *client;
	int part_no;

	struct mutex data_lock;
	struct mutex i2c_rw_lock;
	struct mutex irq_complete;

	bool irq_waiting;
	bool resume_completed;
	bool adc_accuracy;

	int skip_writes;
	int skip_reads;
	int adc_enabled;

	struct sc8541_cfg cfg;

	int ic_role;
	struct delayed_work irq_work;

	int irq_gpio;
	int irq;
	bool present;
	int chip_vendor;
	char log_tag[8];

	int work_mode;
	bool ovpgate_en;
	int resume_flag;
	bool support_wls;
	bool support_multiple_cp;
	int ovpgate_auto_flag;
	int probe_ok;
	struct wakeup_source *quick_revchg_ws;
};

static const u32 sc8541_reg_list[] = {
	0x05, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
	0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x21,
	0x27, 0x28, 0x2d, 0x2e, 0x40, 0x37, 0x38,
};

/* ---------- I2C helpers ---------- */

static int __sc8541_read_byte(struct sc8541_device *sc, u8 reg, u8 *data)
{
	s32 ret;

	if (!sc->resume_completed) {
		mca_log_err("device is suspended\n");
		*data = 0;
		return 0;
	}

	ret = i2c_smbus_read_byte_data(sc->client, reg);
	if (ret < 0) {
		mca_log_err("i2c read fail: can't read from reg 0x%02X\n", reg);
		return ret;
	}

	*data = (u8)ret;
	return 0;
}

static int __sc8541_write_byte(struct sc8541_device *sc, u8 reg, u8 val)
{
	s32 ret;

	if (!sc->resume_completed) {
		mca_log_err("device is suspended\n");
		return 0;
	}

	ret = i2c_smbus_write_byte_data(sc->client, reg, val);
	if (ret < 0) {
		mca_log_err("i2c write fail: can't write 0x%02X to reg 0x%02X: %d\n",
			    val, reg, ret);
		return ret;
	}

	return 0;
}

static int sc8541_read_byte(struct sc8541_device *sc, u8 reg, u8 *data)
{
	int ret;

	if (sc->skip_reads) {
		*data = 0;
		return 0;
	}

	mutex_lock(&sc->i2c_rw_lock);
	ret = __sc8541_read_byte(sc, reg, data);
	mutex_unlock(&sc->i2c_rw_lock);

	return ret;
}

static int sc8541_write_byte(struct sc8541_device *sc, u8 reg, u8 val)
{
	int ret;

	if (sc->skip_writes)
		return 0;

	mutex_lock(&sc->i2c_rw_lock);
	ret = __sc8541_write_byte(sc, reg, val);
	mutex_unlock(&sc->i2c_rw_lock);

	return ret;
}

static int sc8541_update_bits(struct sc8541_device *sc, u8 reg, u8 mask, u8 data)
{
	int ret;
	u8 tmp = 0;

	if (sc->skip_reads || sc->skip_writes)
		return 0;

	mutex_lock(&sc->i2c_rw_lock);
	ret = __sc8541_read_byte(sc, reg, &tmp);
	if (ret) {
		mca_log_err("Failed: reg=%02X, ret=%d\n", reg, ret);
		goto out;
	}

	tmp &= ~mask;
	tmp |= data & mask;

	ret = __sc8541_write_byte(sc, reg, tmp);
	if (ret)
		mca_log_err("Failed: reg=%02X, ret=%d\n", reg, ret);

out:
	mutex_unlock(&sc->i2c_rw_lock);
	return ret;
}

/* ---------- Core IC operations ---------- */

static int sc8541_get_adc_data(struct sc8541_device *sc, int channel, u32 *result)
{
	int ret;
	u8 val_h = 0, val_l = 0;
	u16 raw;
	u32 val;

	ret = sc8541_read_byte(sc, SC8541_REG_25 + (channel << 1), &val_h);
	if (ret)
		return ret;

	ret = sc8541_read_byte(sc, SC8541_REG_25 + (channel << 1) + 1, &val_l);
	if (ret)
		return ret;

	raw = ((u16)val_h << 8) | val_l;
	val = raw;

	if (sc->adc_accuracy) {
		switch (channel) {
		case ADC_IBUS:
			val = (raw * 25) / 10;
			break;
		case ADC_VBUS:
			val = (raw * 375) / 100;
			break;
		case ADC_VAC1:
		case ADC_VAC2:
			val = raw * 5;
			break;
		case ADC_VOUT:
		case ADC_VBAT:
			val = (raw * 125) / 100;
			break;
		case ADC_IBAT:
			val = (raw * 3125) / 1000;
			break;
		case ADC_TSBUS:
			val = (raw * 9766) / 100000;
			break;
		case ADC_TSBAT:
			val = (raw * 9766) / 1000;
			break;
		case ADC_TDIE:
		default:
			val = raw >> 1;
			break;
		}
	}

	*result = val & 0xffff;
	return 0;
}

static int sc8541_enable_ovpgate(struct sc8541_device *sc, bool enable)
{
	int ret;
	int count = 0;
	u8 reg_val = 0;
	bool cur_en = true;

	sc->ovpgate_en = enable;
	if (!sc->resume_flag)
		msleep(30);

	ret = sc8541_update_bits(sc, SC8541_REG_40, BIT(5),
				 enable ? BIT(5) : 0);
	mca_log_info("%s enable %d, ret %d\n", sc->log_tag, enable, ret);

	while (count < SC8541_SET_OVPGATE_COUNT) {
		if (!sc8541_read_byte(sc, SC8541_REG_40, &reg_val)) {
			cur_en = !!(reg_val & BIT(5));
			if (cur_en == sc->ovpgate_en) {
				mca_log_info("ovpgate enable success, value %d\n",
					     reg_val);
				return 0;
			}
		}
		mca_log_info("%s count %d, ovpgate_en %d, penable %d\n",
			     sc->log_tag, count, sc->ovpgate_en, cur_en);
		ret = sc8541_update_bits(sc, SC8541_REG_40, BIT(5),
					 enable ? BIT(5) : 0);
		msleep(10);
		count++;
	}

	return ret;
}

static int sc8541_get_ovpgate_status(struct sc8541_device *sc, bool *enable)
{
	int ret;
	u8 val = 0;

	ret = sc8541_read_byte(sc, SC8541_REG_40, &val);
	mca_log_info("%s ovpgate_status SC8541_REG_40=0x%x\n", sc->log_tag, val);
	if (ret) {
		mca_log_info("%s get ovpgate status fail\n", sc->log_tag);
		return ret;
	}

	*enable = !!(val & BIT(5));
	return 0;
}

static int sc8541_check_charge_enabled(struct sc8541_device *sc, bool *enabled)
{
	int ret;
	u8 val = 0;

	ret = sc8541_read_byte(sc, SC8541_REG_0F, &val);
	mca_log_info(">>>reg [0x0F] = 0x%02x\n", val);
	if (!ret)
		*enabled = !!(val & BIT(4));

	return ret;
}

static int sc8541_set_operation_mode(struct sc8541_device *sc, int mode)
{
	static const int mode_map[6] = { 0, 0, 1, 0, 0, 0 };
	int work_mode;
	int ret = 0;
	u32 th;
	u8 reg_val;

	if (mode < 0 || mode >= 6 || !(BIT(mode) & 0x27)) {
		mca_log_info("%s operation mode error%d\n", sc->log_tag, mode);
		return -1;
	}

	work_mode = mode_map[mode];
	sc->work_mode = work_mode;

	ret |= sc8541_update_bits(sc, SC8541_REG_00, BIT(7), 0);
	ret |= sc8541_update_bits(sc, SC8541_REG_12, BIT(7), BIT(7));
	ret |= sc8541_update_bits(sc, SC8541_REG_02, BIT(7), BIT(7));
	ret |= sc8541_update_bits(sc, SC8541_REG_08, BIT(7), 0);
	ret |= sc8541_update_bits(sc, SC8541_REG_05, BIT(7), 0);
	ret |= sc8541_update_bits(sc, SC8541_REG_01, BIT(7), 0);

	th = sc->cfg.bat_ovp_th > 3840 ? sc->cfg.bat_ovp_th : 3840;
	ret |= sc8541_update_bits(sc, SC8541_REG_00, 0x7f, (th - 3840) / 10);

	th = sc->cfg.bat_ovp_alarm_th > 3840 ? sc->cfg.bat_ovp_alarm_th : 3840;
	ret |= sc8541_update_bits(sc, SC8541_REG_01, 0x7f, (th - 3840) / 10);

	ret |= sc8541_update_bits(sc, SC8541_REG_02, 0x7f, 0x50);

	th = sc->cfg.bus_ocp_th[work_mode] > 1000 ?
	     sc->cfg.bus_ocp_th[work_mode] : 1000;
	ret |= sc8541_update_bits(sc, SC8541_REG_08, 0x1f, (th - 1000) / 250);

	th = sc->cfg.bus_ovp_th[work_mode] > 7000 ?
	     sc->cfg.bus_ovp_th[work_mode] : 7000;
	ret |= sc8541_update_bits(sc, SC8541_REG_06, 0xff, (th - 7000) / 50);

	switch (sc->cfg.usb_ovp_th[work_mode]) {
	case 10500:
		reg_val = 0x20;
		break;
	case 12000:
		reg_val = 0x40;
		break;
	case 14000:
		reg_val = 0x60;
		break;
	case 16000:
		reg_val = 0x80;
		break;
	case 18000:
		reg_val = 0xa0;
		break;
	default:
		reg_val = 0x00;
		break;
	}
	ret |= sc8541_update_bits(sc, SC8541_REG_0E, 0xe0, reg_val);

	mca_log_info("%s set operation mode %d reg %d work_mode %d\n",
		     sc->log_tag, mode, work_mode, sc->work_mode);

	ret |= sc8541_update_bits(sc, SC8541_REG_0F, BIT(3), work_mode << 3);
	return ret;
}

static int sc8541_init_ACDRV1_mode(struct sc8541_device *sc)
{
	int ret;
	u32 vac1 = 0, vbus = 0;

	if (sc->support_wls && sc->ic_role != CP_ROLE_SLAVE) {
		ret = sc8541_update_bits(sc, SC8541_REG_23, BIT(7), BIT(7));
		ret |= sc8541_get_adc_data(sc, ADC_VAC1, &vac1);
		ret |= sc8541_get_adc_data(sc, ADC_VBUS, &vbus);
		if (!ret && vac1 >= 4001) {
			ret = platform_class_wireless_set_enable_mode(0, false);
			mca_log_err("%s not set manual vac1 %d, vbus %d, ret %d\n",
				    sc->log_tag, vac1, vbus, ret);
			if (ret)
				return -EPROBE_DEFER;
			sc->ovpgate_auto_flag = 1;
			return 0;
		}
	}

	ret = sc8541_update_bits(sc, SC8541_REG_40, BIT(6), BIT(6));
	ret |= sc8541_enable_ovpgate(sc, true);
	return ret;
}

static int sc8541_init_device(struct sc8541_device *sc)
{
	int ret;
	int retry = SC8541_INIT_RETRY_MAX;
	u8 deglitch_val;

	sc8541_update_bits(sc, SC8541_REG_0F, BIT(7), 0);

	do {
		ret = sc8541_update_bits(sc, SC8541_REG_10, BIT(2), BIT(2));
		mca_log_err("sc8541_enable_wdt %d\n", 0);

		sc8541_update_bits(sc, SC8541_REG_23, BIT(6), 0);
		sc8541_update_bits(sc, SC8541_REG_23, BIT(1), 0);
		sc8541_update_bits(sc, SC8541_REG_23, BIT(0), 0);

		sc8541_update_bits(sc, SC8541_REG_24, BIT(6), 0);
		sc8541_update_bits(sc, SC8541_REG_24, BIT(5), 0);
		sc8541_update_bits(sc, SC8541_REG_24, BIT(4), 0);
		sc8541_update_bits(sc, SC8541_REG_24, BIT(3), 0);
		sc8541_update_bits(sc, SC8541_REG_24, BIT(2), 0);
		sc8541_update_bits(sc, SC8541_REG_24, BIT(1), 0);
		sc8541_update_bits(sc, SC8541_REG_24, BIT(0), 0);

		ret |= sc8541_init_ACDRV1_mode(sc);
		if (ret == -EPROBE_DEFER)
			return ret;

		ret |= sc8541_update_bits(sc, SC8541_REG_03, BIT(7), BIT(7));
		ret |= sc8541_update_bits(sc, SC8541_REG_03, 0x7f, 0x44);
		ret |= sc8541_update_bits(sc, SC8541_REG_06, BIT(7), 0);
		ret |= sc8541_update_bits(sc, SC8541_REG_07, BIT(7), BIT(7));
		ret |= sc8541_update_bits(sc, SC8541_REG_07, 0x7f, 0x22);
		ret |= sc8541_update_bits(sc, SC8541_REG_0A, BIT(3), BIT(3));
		ret |= sc8541_update_bits(sc, SC8541_REG_0A, BIT(2), BIT(2));

		switch (sc->cfg.bus_ucp_fall_deglitch) {
		case 5000:
			deglitch_val = 0x04;
			break;
		case 50000:
			deglitch_val = 0x08;
			break;
		case 150000:
			deglitch_val = 0x0c;
			break;
		default:
			deglitch_val = 0x00;
			break;
		}
		ret |= sc8541_update_bits(sc, SC8541_REG_11, 0x0c, deglitch_val);
		ret |= sc8541_update_bits(sc, SC8541_REG_11, 0x70, 0x70);
		ret |= sc8541_update_bits(sc, SC8541_REG_20, BIT(5), BIT(5));
		ret |= sc8541_update_bits(sc, SC8541_REG_0D, 0xff, 0);
		ret |= sc8541_update_bits(sc, SC8541_REG_0C, 0xff, 0);
		ret |= sc8541_set_operation_mode(sc, CP_MODE_FORWARD_2_1);
		ret |= sc8541_update_bits(sc, SC8541_REG_23, BIT(7), 0);
		ret |= sc8541_update_bits(sc, SC8541_REG_0B, 0xff, 0x82);

		if (ret >= 0) {
			mca_log_err("%s success to init CP device\n", sc->log_tag);
			return ret;
		}
	} while (--retry > 0);

	return ret;
}

static void sc8541_abnormal_charging_judge(struct sc8541_device *sc, u8 *regs)
{
	/*
	 * regs[] indices correspond to sc8541_reg_list[]:
	 * [7]=0x15, [9]=0x17, [10]=0x18, [11]=0x19, [12]=0x1a, [13]=0x1b
	 */
	u8 r15 = regs[7];
	u8 r17 = regs[9];
	u8 r18 = regs[10];
	u8 r19 = regs[11];
	u8 r1a = regs[12];
	u8 r1b = regs[13];
	u32 tdie = 0;

	if (!(r15 & BIT(5))) {
		mca_log_info("VOUT UVLO\n");
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_VOUT_UVLO, NULL);
	}

	if ((r15 & 0x1c) != 0x1c)
		mca_log_info("%s VIN have problem\n", sc->log_tag);

	if (r17 & BIT(4))
		mca_log_info("%s VBUS_ERRORHI_STAT\n", sc->log_tag);

	if (r17 & BIT(3))
		mca_log_info("%sVBUS_ERRORLO_STAT\n", sc->log_tag);

	if (r18 & BIT(7)) {
		mca_log_info("%s VBAT_OVP\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_VBAT_OVP, NULL);
	}

	if (r18 & BIT(4)) {
		mca_log_info("%s IBAT_OCP\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_IBAT_OCP, NULL);
	}

	if (r18 & BIT(1)) {
		mca_log_info("%s VBUS_OVP\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_VBUS_OVP, NULL);
	}

	if (r19 & BIT(7)) {
		mca_log_info("%s IBUS_OCP\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_IBUS_OCP, NULL);
	}

	if (r19 & BIT(5)) {
		mca_log_info("%s IBUS_UCP_FALL_FLAG\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_IBUS_UCP, NULL);
	}

	if (r1a & BIT(7)) {
		mca_log_info("%s VAC1_OVP[USB]\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_VUSB_OVP, NULL);
	}

	if (r1a & BIT(6)) {
		mca_log_info("%s VAC2_OVP[WPC]\n", sc->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_VWPC_OVP, NULL);
	}

	if (r1b & BIT(0))
		mca_log_info("%s WTD_TIMEOUT ARCH-TF-CHARGER\n", sc->log_tag);

	if (r1b & BIT(1)) {
		sc8541_get_adc_data(sc, ADC_TDIE, &tdie);
		mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
				       MCA_EVENT_CP_TSHUT_FLAG, &tdie);
		mca_log_info("%s TDIE_ALM_FLAG, temp = %d\n", sc->log_tag, tdie);
	}
}

static void sc8541_dump_important_regs(struct sc8541_device *sc)
{
	u8 regs[ARRAY_SIZE(sc8541_reg_list)] = { 0 };
	char buf[256] = { 0 };
	int i, len = 0;

	for (i = 0; i < ARRAY_SIZE(sc8541_reg_list); i++) {
		sc8541_read_byte(sc, sc8541_reg_list[i], &regs[i]);
		len += scnprintf(buf + strlen(buf), sizeof(buf) - len,
				 "[0x%02X]=0x%02X,", sc8541_reg_list[i], regs[i]);
		if (i == ARRAY_SIZE(sc8541_reg_list) - 1 || ((i + 1) & 0x7) == 0) {
			mca_log_info("%s %s\n", sc->log_tag, buf);
			memset(buf, 0, sizeof(buf));
			len = 0;
		}
	}

	if (!(regs[9] & BIT(6)) || (regs[13] & BIT(1))) {
		mca_log_info(" %s cp switching stop, enter abnormal charging judge\n",
			     sc->log_tag);
		sc8541_abnormal_charging_judge(sc, regs);
	}
}

/* ---------- IRQ handling ---------- */

static void sc8541_irq_handler(struct work_struct *work)
{
	struct sc8541_device *sc = container_of(work, struct sc8541_device,
						irq_work.work);
	u8 val = 0;
	int ret;

	if (!sc8541_read_byte(sc, SC8541_REG_15, &val)) {
		if (val & BIT(4)) {
			mca_event_block_notify(MCA_EVENT_TYPE_CP_INFO,
					       MCA_EVENT_CP_VUSB_INSERT, NULL);
			if (sc->ovpgate_auto_flag) {
				ret = sc8541_update_bits(sc, SC8541_REG_40,
							 BIT(6), BIT(6));
				sc->ovpgate_auto_flag = 0;
				ret |= sc8541_enable_ovpgate(sc, true);
				mca_log_err("switch ovpgate to manual, ret %d\n", ret);
			}
		}
	}

	mca_log_err("%s hanler %s\n", sc->log_tag, __func__);
	sc8541_dump_important_regs(sc);
}

static irqreturn_t sc8541_int_isr(int irq, void *dev_id)
{
	struct sc8541_device *sc = dev_id;

	mca_log_info("%s %s\n", sc->log_tag, __func__);
	schedule_delayed_work(&sc->irq_work, 0);

	return IRQ_HANDLED;
}

/* ---------- Platform CP ops ---------- */

static int ops_cp_enable_charge(bool enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	mca_log_err("sc8541 charger %s\n", enable ? "enable" : "disable");
	ret = sc8541_update_bits(sc, SC8541_REG_0F, BIT(4),
				 enable ? BIT(4) : 0);
	if (ret)
		mca_log_err("%s failed enable cp charge\n", sc->log_tag);

	return ret;
}

static int ops_cp_get_charge_enable(bool *enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_check_charge_enabled(sc, enable);
	if (ret)
		mca_log_err("%s failed get enable cp charge status ret =%d\n",
			    sc->log_tag, ret);

	return ret;
}

static int ops_cp_get_present(bool *present, void *data)
{
	struct sc8541_device *sc = data;

	*present = sc->present;
	return 0;
}

static int ops_cp_get_vbatt(u32 *vbatt, void *data)
{
	return sc8541_get_adc_data(data, ADC_VBAT, vbatt);
}

static int ops_cp_get_ibatt(u32 *ibatt, void *data)
{
	return sc8541_get_adc_data(data, ADC_IBAT, ibatt);
}

static int ops_cp_get_battery_temmperature(u32 *tbat, void *data)
{
	return sc8541_get_adc_data(data, ADC_TSBAT, tbat);
}

static int ops_cp_get_vbus(u32 *vbus, void *data)
{
	return sc8541_get_adc_data(data, ADC_VBUS, vbus);
}

static int ops_cp_get_ibus(u32 *ibus, void *data)
{
	return sc8541_get_adc_data(data, ADC_IBUS, ibus);
}

static int ops_cp_enable_ovpgate(bool enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	sc8541_update_bits(sc, SC8541_REG_40, BIT(6), BIT(6));
	ret = sc8541_enable_ovpgate(sc, enable);
	if (ret)
		mca_log_info("%s failed enable cp acdrv manual\n", sc->log_tag);

	return ret;
}

static int ops_cp_enable_ovpgate_with_check(int type, bool enable, void *data)
{
	struct sc8541_device *sc = data;
	static int ovp_type;
	static bool ovp_enable_flag = true;
	int ret;

	if (enable) {
		ovp_type &= ~BIT(type);
		if (ovp_type || ovp_enable_flag)
			return 0;
	} else {
		ovp_type |= BIT(type);
		if (!ovp_enable_flag)
			return 0;
	}

	ovp_enable_flag = enable;
	ret = sc8541_update_bits(sc, SC8541_REG_40, BIT(6), BIT(6));
	ret |= sc8541_enable_ovpgate(sc, enable);
	if (ret)
		mca_log_info("%s failed enable cp ovpgate with check\n", sc->log_tag);

	return ret;
}

static int ops_cp_get_ovpgate_status(bool *enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_get_ovpgate_status(sc, enable);
	if (ret)
		mca_log_info("%s failed enable cp acdrv manual\n", sc->log_tag);

	return ret;
}

static int ops_cp_get_vusb(u32 *vusb, void *data)
{
	return sc8541_get_adc_data(data, ADC_VAC1, vusb);
}

static int ops_cp_set_busovp(int val, void *data)
{
	struct sc8541_device *sc = data;
	int ret;
	int th = val > 7000 ? val : 7000;

	ret = sc8541_update_bits(sc, SC8541_REG_06, 0xff, (th - 7000) / 50);
	if (ret)
		mca_log_err("%s failed set cp busovp\n", sc->log_tag);

	return ret;
}

static int ops_cp_set_mode(int mode, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_set_operation_mode(sc, mode);
	if (ret)
		mca_log_err("%s failed set cp charge mode\n", sc->log_tag);

	return ret;
}

static int ops_cp_get_mode(int *mode, void *data)
{
	struct sc8541_device *sc = data;
	int ret;
	u8 val = 0;

	ret = sc8541_read_byte(sc, SC8541_REG_0F, &val);
	if (ret) {
		*mode = 0;
		mca_log_err("%s failed to get div_mode\n", sc->log_tag);
		return ret;
	}

	*mode = (val >> 3) & 0x1;
	return 0;
}

static int ops_cp_device_init(int value, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_init_device(sc);
	if (ret)
		mca_log_err("%s failed init cp init device\n", sc->log_tag);

	return ret;
}

static int ops_cp_enable_adc(bool enable, void *data)
{
	return sc8541_update_bits(data, SC8541_REG_23, BIT(7),
				  enable ? BIT(7) : 0);
}

static int ops_cp_get_bypass_support(bool *status, void *data)
{
	*status = true;
	mca_log_info("%s %d\n", __func__, 1);
	return 0;
}

static int ops_cp_dump_register(void *data)
{
	sc8541_dump_important_regs(data);
	return 0;
}

static int ops_cp_get_chip_vendor(int *chip_vendor, void *data)
{
	struct sc8541_device *sc = data;

	*chip_vendor = sc->chip_vendor;
	mca_log_info("%s %d\n", sc->log_tag, sc->chip_vendor);
	return 0;
}

static int ops_enable_acdrv_manual(bool enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_update_bits(sc, SC8541_REG_40, BIT(6),
				 enable ? BIT(6) : 0);
	if (ret)
		mca_log_info("%s failed enable cp acdrv manual\n", sc->log_tag);

	return ret;
}

static int ops_cp_get_int_stat(int channel, bool *result, void *data)
{
	struct sc8541_device *sc = data;
	int ret;
	u8 val = 0;

	ret = sc8541_read_byte(sc, SC8541_REG_15, &val);
	switch (channel) {
	case CP_VBUS_PRESENT_STAT:
		*result = !!(val & BIT(2));
		break;
	case VOUT_INSERT_STAT:
		*result = !!(val & BIT(3));
		break;
	case VOUT_OK_CHG_STAT:
		*result = !!(val & BIT(4));
		break;
	default:
		*result = false;
		break;
	}

	if (ret)
		mca_log_info("failed get int stat %d\n", channel);

	return ret;
}

static int ops_cp_get_errorhl_stat(int *stat, void *data)
{
	struct sc8541_device *sc = data;
	int ret;
	u8 val = 0;

	ret = sc8541_read_byte(sc, SC8541_REG_17, &val);
	if (ret) {
		mca_log_err("%s get pmid error stat fail\n", sc->log_tag);
		return ret;
	}

	*stat = CP_PMID_ERROR_OK;
	if (val & BIT(3))
		*stat = CP_PMID_ERROR_LOW;
	else if (val & BIT(4))
		*stat = CP_PMID_ERROR_HIGH;

	mca_log_info("%s val: 0x%02x, stat: %d", sc->log_tag, val, *stat);
	return 0;
}

static int ops_cp_enable_busucp(bool enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_update_bits(sc, SC8541_REG_05, BIT(7),
				 enable ? 0 : BIT(7));
	if (ret)
		mca_log_err("%s failed to [%d] busucp ret=%d\n",
			    sc->log_tag, enable, ret);

	return ret;
}

static int ops_cp_get_tdie(int *tdie, void *data)
{
	u32 val = 0;
	int ret;

	ret = sc8541_get_adc_data(data, ADC_TDIE, &val);
	if (!ret)
		*tdie = (int)val;

	return ret;
}

static int ops_cp_set_revchg(bool enable, void *data)
{
	struct sc8541_device *sc = data;
	int retry;
	bool ovp_en, chg_en;
	u8 reg_val = 0;
	int mode;

	for (retry = 0; retry < 10; retry++) {
		ovp_en = false;
		chg_en = false;

		if (enable) {
			sc8541_update_bits(sc, SC8541_REG_40, BIT(6), BIT(6));
			sc8541_enable_ovpgate(sc, true);
			sc8541_get_ovpgate_status(sc, &ovp_en);
			mca_log_info("ovpgate_enable status: %d", ovp_en);
			if (ovp_en)
				return 0;
		} else {
			mca_log_err("sc8541 charger %s\n", "disable");
			sc8541_update_bits(sc, SC8541_REG_0F, BIT(4), 0);
			sc8541_set_operation_mode(sc, CP_MODE_FORWARD_2_1);
			sc8541_get_ovpgate_status(sc, &ovp_en);

			reg_val = 0;
			sc8541_read_byte(sc, SC8541_REG_0F, &reg_val);
			mode = (reg_val >> 3) & 0x1;

			sc8541_check_charge_enabled(sc, &chg_en);
			mca_log_info("cp mode: %d, charging_enable: %d",
				     mode, chg_en);
			if (!mode && !chg_en)
				return 0;
		}

		mca_log_info("%s failed set revchg: retry:%d \n",
			     sc->log_tag, retry);
		msleep(20);
	}

	return -1;
}

static int ops_cp_get_probe_status(void *data)
{
	struct sc8541_device *sc = data;

	return sc->probe_ok ? 0 : 1;
}

static int ops_cp_set_manual_revchg_mode(bool enable, void *data)
{
	struct sc8541_device *sc = data;
	int ret;

	ret = sc8541_update_bits(sc, SC8541_REG_05, BIT(7),
				 enable ? BIT(7) : 0);
	ret |= sc8541_update_bits(sc, SC8541_REG_05, BIT(2),
				  enable ? BIT(2) : 0);
	ret |= sc8541_update_bits(sc, SC8541_REG_41, BIT(7),
				  enable ? BIT(7) : 0);
	ret |= sc8541_update_bits(sc, SC8541_REG_41, BIT(4),
				  enable ? BIT(4) : 0);
	if (ret)
		mca_log_err("%s set revchg fail %d, ret %d\n",
			    sc->log_tag, enable, ret);

	if (sc->quick_revchg_ws) {
		if (enable) {
			if (!sc->quick_revchg_ws->active) {
				mca_log_info("awake quick revchg lock \n");
				__pm_stay_awake(sc->quick_revchg_ws);
			} else {
				mca_log_info("quick revchg Locked, ignore...\n");
			}
		} else {
			if (sc->quick_revchg_ws->active) {
				mca_log_info("Release quick revchg lock \n");
				__pm_relax(sc->quick_revchg_ws);
			} else {
				mca_log_info("quick revchg released, ignore...\n");
			}
		}
	}

	return ret;
}

static int ops_cp_enable_vbus_errorhi(bool enable, void *data)
{
	return sc8541_update_bits(data, SC8541_REG_21, BIT(4),
				  enable ? 0 : BIT(4));
}

static int ops_cp_enable_vbus_errorlo(bool enable, void *data)
{
	return sc8541_update_bits(data, SC8541_REG_21, BIT(3),
				  enable ? 0 : BIT(3));
}

static struct platform_class_cp_ops sc8541_chg_ops = {
	.cp_set_enable = ops_cp_enable_charge,
	.cp_get_enabled = ops_cp_get_charge_enable,
	.cp_get_present = ops_cp_get_present,
	.cp_get_battery_voltage = ops_cp_get_vbatt,
	.cp_get_battery_current = ops_cp_get_ibatt,
	.cp_get_battery_temperature = ops_cp_get_battery_temmperature,
	.cp_get_bus_voltage = ops_cp_get_vbus,
	.cp_get_bus_current = ops_cp_get_ibus,
	.cp_enable_ovpgate = ops_cp_enable_ovpgate,
	.cp_enable_ovpgate_with_check = ops_cp_enable_ovpgate_with_check,
	.cp_get_ovpgate_status = ops_cp_get_ovpgate_status,
	.cp_get_usb_voltage = ops_cp_get_vusb,
	.cp_set_busovp = ops_cp_set_busovp,
	.cp_set_mode = ops_cp_set_mode,
	.cp_get_mode = ops_cp_get_mode,
	.cp_device_init = ops_cp_device_init,
	.cp_enable_adc = ops_cp_enable_adc,
	.cp_get_bypass_support = ops_cp_get_bypass_support,
	.cp_dump_register = ops_cp_dump_register,
	.cp_get_chip_vendor = ops_cp_get_chip_vendor,
	.cp_enable_acdrv_manual = ops_enable_acdrv_manual,
	.cp_get_int_stat = ops_cp_get_int_stat,
	.cp_get_errorhl_stat = ops_cp_get_errorhl_stat,
	.cp_enable_busucp = ops_cp_enable_busucp,
	.cp_get_tdie = ops_cp_get_tdie,
	.cp_set_revchg = ops_cp_set_revchg,
	.cp_get_probe_ok = ops_cp_get_probe_status,
	.cp_set_manual_revchg_mode = ops_cp_set_manual_revchg_mode,
	.cp_enable_vbus_errorhi = ops_cp_enable_vbus_errorhi,
	.cp_enable_vbus_errorlo = ops_cp_enable_vbus_errorlo,
};

static int sc8541_register_platform(struct sc8541_device *sc)
{
	sc8541_update_bits(sc, SC8541_REG_0F, BIT(7), 0);
	return platform_class_cp_register_ops(sc->ic_role, &sc8541_chg_ops, sc);
}

/* ---------- Debugfs ---------- */

static struct {
	int address;
	int count;
} reg_info;

static ssize_t cp_debugfs_show(void *priv_data, char *buf)
{
	struct mca_debugfs_attr_data *attr_data = priv_data;
	struct mca_debugfs_attr_info *attr_info;
	struct sc8541_device *sc;
	char tmp[600] = { 0 };
	int i;
	u8 val = 0;
	ssize_t count = 0;

	if (!attr_data || !attr_data->private || !attr_data->attr_info) {
		mca_log_err("null pointer show\n");
		return 0;
	}

	attr_info = attr_data->attr_info;
	sc = attr_data->private;

	switch (attr_info->debugfs_attr_name) {
	case CP_DEBUG_PROP_ADDRESS:
		return scnprintf(buf, PAGE_SIZE, "%02x\n", reg_info.address);
	case CP_DEBUG_PROP_COUNT:
		return scnprintf(buf, PAGE_SIZE, "%x\n", reg_info.count);
	case CP_DEBUG_PROP_DATA:
		for (i = 0; i < reg_info.count && count < PAGE_SIZE - 1; i++) {
			val = 0;
			sc8541_read_byte(sc, reg_info.address + i, &val);
			count += scnprintf(tmp, sizeof(tmp), "%02x: %02x\n",
					   reg_info.address + i, val);
			strlcat(buf, tmp, PAGE_SIZE);
		}
		return count;
	default:
		return 0;
	}
}

static ssize_t cp_debugfs_store(void *priv_data, const char *buf, size_t count)
{
	struct mca_debugfs_attr_data *attr_data = priv_data;
	struct mca_debugfs_attr_info *attr_info;
	struct sc8541_device *sc;
	int val = 0;

	if (!attr_data || !attr_data->private || !attr_data->attr_info) {
		mca_log_err("null pointer store\n");
		return count;
	}

	attr_info = attr_data->attr_info;
	sc = attr_data->private;

	if (kstrtoint(buf, 16, &val))
		return -EINVAL;

	switch (attr_info->debugfs_attr_name) {
	case CP_DEBUG_PROP_ADDRESS:
		reg_info.address = val;
		break;
	case CP_DEBUG_PROP_COUNT:
		reg_info.count = clamp(val, 1, SC8541_MAX_REG_COUNT);
		break;
	case CP_DEBUG_PROP_DATA:
		sc8541_write_byte(sc, reg_info.address, (u8)val);
		break;
	default:
		break;
	}

	return count;
}

static struct mca_debugfs_attr_info cp_debugfs_field_tbl[] = {
	mca_debugfs_attr(cp_debugfs, 0664, CP_DEBUG_PROP_ADDRESS, address),
	mca_debugfs_attr(cp_debugfs, 0664, CP_DEBUG_PROP_COUNT, count),
	mca_debugfs_attr(cp_debugfs, 0600, CP_DEBUG_PROP_DATA, data),
};

/* ---------- DT parse & probe ---------- */

static int sc8541_parse_dt(struct sc8541_device *sc)
{
	struct device_node *np = sc->dev->of_node;

	if (!np) {
		mca_log_err("device tree info missing\n");
		return -EINVAL;
	}

	mca_parse_dts_u32(np, "ic_role", &sc->ic_role, 0);
	if (sc->ic_role == CP_ROLE_SLAVE)
		strscpy(sc->log_tag, "[1]", sizeof(sc->log_tag));
	else
		strscpy(sc->log_tag, "[0]", sizeof(sc->log_tag));

	sc->irq_gpio = of_get_named_gpio(np, "cp-int", 0);
	if (sc->irq_gpio < 0) {
		mca_log_err("%s failed to parse irq_gpio\n", sc->log_tag);
		return -EINVAL;
	}

	mca_parse_dts_u32(np, "bat-ovp-threshold", &sc->cfg.bat_ovp_th, 4500);
	mca_parse_dts_u32(np, "bat-ovp-alarm-threshold", &sc->cfg.bat_ovp_alarm_th, 4400);
	mca_parse_dts_u32(np, "bus-ucp-fall-deglitch", &sc->cfg.bus_ucp_fall_deglitch, 150000);
	mca_log_info("%s bat_ovp_th %d, bat_ovp_alarm_th %d, bus_ucp_fall_deglitch %d\n",
		     sc->log_tag, sc->cfg.bat_ovp_th, sc->cfg.bat_ovp_alarm_th,
		     sc->cfg.bus_ucp_fall_deglitch);

	mca_parse_dts_u32_array(np, "bus-ovp-threshold", sc->cfg.bus_ovp_th, 2);
	mca_log_info("%s bus_ovp [%d,%d,%d]\n",
		     sc->log_tag, sc->cfg.bus_ovp_th[0], sc->cfg.bus_ovp_th[1], 0);

	mca_parse_dts_u32_array(np, "bus-ocp-threshold", sc->cfg.bus_ocp_th, 2);
	mca_log_info("%s bus_ocp [%d,%d,%d]\n",
		     sc->log_tag, sc->cfg.bus_ocp_th[0], sc->cfg.bus_ocp_th[1], 0);

	mca_parse_dts_u32_array(np, "usb-ovp-threshold", sc->cfg.usb_ovp_th, 2);
	mca_log_info("%s bus_ocp [%d,%d,%d]\n",
		     sc->log_tag, sc->cfg.usb_ovp_th[0], sc->cfg.usb_ovp_th[1], 0);

	sc->support_wls = !!of_find_property(np, "support-wls", NULL);
	mca_log_info("%s support-wls %d\n", sc->log_tag, sc->support_wls);

	sc->support_multiple_cp = !!of_find_property(np, "support-multiple-cp", NULL);
	mca_log_info("%s support-multiple-cp %d\n", sc->log_tag, sc->support_multiple_cp);

	return 0;
}

static int sc8541_detect_device(struct sc8541_device *sc)
{
	int ret;
	u8 val = 0;

	ret = sc8541_read_byte(sc, SC8541_REG_22, &val);
	if (!ret)
		sc->part_no = val;

	mca_log_info("%s sucess read device id = %x\n", sc->log_tag, val);
	if (val != SC8541_DEVICE_ID) {
		mca_log_info("%s device_id is invalid\n", sc->log_tag);
		return -ENODEV;
	}

	return 0;
}

static int sc8541_register_irq(struct sc8541_device *sc)
{
	int ret;

	ret = devm_gpio_request_one(sc->dev, sc->irq_gpio, 0, dev_name(sc->dev));
	if (ret < 0) {
		mca_log_info(" %s failed to master request gpio\n", sc->log_tag);
		return ret;
	}

	sc->irq = gpio_to_irq(sc->irq_gpio);
	if (sc->irq < 0) {
		mca_log_info("%s failed to master get gpio_irq\n", sc->log_tag);
		return -EINVAL;
	}

	ret = request_threaded_irq(sc->irq, sc8541_int_isr, NULL,
				   IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
				   dev_name(sc->dev), sc);
	if (ret < 0) {
		mca_log_info("%s failed to master request irq\n", sc->log_tag);
		return ret;
	}

	enable_irq_wake(sc->irq);
	return 0;
}

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 9))
static int sc8541_probe(struct i2c_client *client)
#else
static int sc8541_probe(struct i2c_client *client,
			const struct i2c_device_id *id)
#endif
{
	struct sc8541_device *sc;
	u8 mievent_data[8] = { 0 };
	int ret;

	sc = devm_kzalloc(&client->dev, sizeof(*sc), GFP_KERNEL);
	if (!sc)
		return -ENOMEM;

	sc->dev = &client->dev;
	sc->client = client;
	i2c_set_clientdata(client, sc);

	mutex_init(&sc->i2c_rw_lock);
	mutex_init(&sc->data_lock);
	mutex_init(&sc->irq_complete);

	sc->irq_waiting = false;
	sc->resume_completed = true;
	sc->adc_accuracy = true;
	sc->ovpgate_en = true;

	ret = sc8541_parse_dt(sc);
	if (ret) {
		mca_log_err(" %s failed to parse DTS\n", sc->log_tag);
		return -1;
	}

	ret = sc8541_detect_device(sc);
	if (ret) {
		mca_log_err("No sc8541 device found!\n");
		if (!sc->support_multiple_cp)
			mca_charge_mievent_report(59, mievent_data, 2);
		return -ENODEV;
	}

	sc->chip_vendor = 0;
	sc->resume_flag = 1;
	INIT_DELAYED_WORK(&sc->irq_work, sc8541_irq_handler);

	ret = sc8541_init_device(sc);
	if (ret) {
		mca_log_err("Failed to init device\n");
		if (ret != -EPROBE_DEFER)
			mca_charge_mievent_report(59, mievent_data, 2);
		return ret;
	}

	ret = sc8541_register_irq(sc);
	if (ret) {
		mca_log_err("%s failed to int irq\n", sc->log_tag);
		return -1;
	}

	sc8541_register_platform(sc);

	sc->quick_revchg_ws = wakeup_source_register(sc->dev, "quick_revchg_wakelock");
	if (!sc->quick_revchg_ws)
		mca_log_err("Failed to register quick_revchg wake lock\n");

	reg_info.address = SC8541_REG_00;
	reg_info.count = 1;
	sc->present = true;
	mca_debugfs_create_group(sc->ic_role == CP_ROLE_SLAVE ? "sc85xx_01" : "sc85xx_00",
				 cp_debugfs_field_tbl,
				 ARRAY_SIZE(cp_debugfs_field_tbl), sc);

	sc->probe_ok = 1;
	mca_log_err("%s probe success %d\n", sc->log_tag, 0);
	return 0;
}

static void sc8541_remove(struct i2c_client *client)
{
	struct sc8541_device *sc = i2c_get_clientdata(client);

	sc8541_update_bits(sc, SC8541_REG_23, BIT(7), 0);
	sc->adc_enabled = 0;
}

static void sc8541_shutdown(struct i2c_client *client)
{
	struct sc8541_device *sc = i2c_get_clientdata(client);

	sc8541_update_bits(sc, SC8541_REG_23, BIT(7), 0);
	if (sc->support_wls) {
		sc8541_update_bits(sc, SC8541_REG_10, 0x18, 0x10);
		sc8541_update_bits(sc, SC8541_REG_10, BIT(2), 0);
		mca_log_err("sc8541_enable_wdt %d\n", 1);
	}
	mca_log_err("sc8541_shutdown!");
	sc->adc_enabled = 0;
}

static int sc8541_suspend(struct device *dev)
{
	struct sc8541_device *sc = dev_get_drvdata(dev);

	mutex_lock(&sc->irq_complete);
	sc->resume_completed = false;
	mutex_unlock(&sc->irq_complete);

	sc8541_update_bits(sc, SC8541_REG_23, BIT(7), 0);
	sc->adc_enabled = 0;
	sc->resume_flag = 0;
	mca_log_err("Suspend successfully!");
	return 0;
}

static int sc8541_resume(struct device *dev)
{
	struct sc8541_device *sc = dev_get_drvdata(dev);

	if (!sc) {
		mca_log_err("sc get_i2c_client fail!");
		return -1;
	}

	mutex_lock(&sc->irq_complete);
	sc->resume_completed = true;
	mutex_unlock(&sc->irq_complete);

	sc->resume_flag = 1;
	mca_log_err("Resume successfully!");
	return 0;
}

static int sc8541_suspend_noirq(struct device *dev)
{
	struct sc8541_device *sc = dev_get_drvdata(dev);

	if (sc->irq_waiting) {
		pr_err_ratelimited("[sc8541] %s: Aborting suspend, an interrupt was detected while suspending\n",
				   __func__);
		return -EBUSY;
	}

	return 0;
}

static const struct dev_pm_ops sc8541_pm_ops = {
	.suspend = sc8541_suspend,
	.resume = sc8541_resume,
	.suspend_noirq = sc8541_suspend_noirq,
};

static const struct of_device_id sc8541_of_match_device_table[] = {
	{ .compatible = "sc8541" },
	{ .compatible = "sc8541_master" },
	{ .compatible = "sc8541_slave" },
	{},
};
MODULE_DEVICE_TABLE(of, sc8541_of_match_device_table);

static struct i2c_driver sc8541_driver = {
	.driver = {
		.name = "sc8541_charger_pump",
		.owner = THIS_MODULE,
		.of_match_table = sc8541_of_match_device_table,
		.pm = &sc8541_pm_ops,
	},
	.probe = sc8541_probe,
	.remove = sc8541_remove,
	.shutdown = sc8541_shutdown,
};

module_i2c_driver(sc8541_driver);

MODULE_DESCRIPTION("SC sc8541 Charge Pump Driver");
MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("tianye9@xiaomi.com");
