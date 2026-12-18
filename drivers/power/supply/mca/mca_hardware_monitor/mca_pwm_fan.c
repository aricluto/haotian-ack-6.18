// SPDX-License-Identifier: GPL-2.0
/*
 * mca_pwm_fan.c
 *
 * Xiaomi MCA PWM fan controller driver
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/pwm.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#include <mca/common/mca_event.h>
#include <mca/common/mca_hwid.h>
#include <mca/common/mca_log.h>
#include <mca/common/mca_parse_dts.h>
#include <mca/common/mca_sysfs.h>

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "xm_fan"
#endif

#define PWM_FAN_DEFAULT_FREQ		37500
#define PWM_FAN_DEFAULT_LDO_UV		3056000
#define PWM_FAN_MAX_DUTY		100
#define PWM_FAN_LEVEL_MAX		5
#define PWM_FAN_DBG_OFF			100
#define PWM_FAN_SPEED_NOT_READY		2
#define PWM_FAN_NAME_LEN		20
#define PWM_FAN_UEVENT_BUF_LEN		500

enum pwm_fan_sysfs_attr {
	FAN_SYSFS_SUPPORT = 0,
	FAN_SYSFS_PWM_DUTY,
	FAN_SYSFS_TARGET_LEVEL,
	FAN_SYSFS_REAL_SPEED,
};

struct pwm_fan_speed_adjust_cfg {
	u32 min_speed;
	u32 max_speed;
	u32 speed_gap_th;
	u32 max_adjust_cnt;
	u32 min_duty;
	u32 max_duty;
};

struct pwm_fan_duty_speed {
	u32 duty;
	u32 speed;
};

struct pwm_fan_ctx {
	char name[PWM_FAN_NAME_LEN];
	struct device *dev;
	struct mutex lock;
	struct regulator *ldo;
	struct notifier_block ldo_nb;
	struct pwm_device *pwm;
	struct pwm_state pwm_state;
	bool fan_support;
	bool enabled;
	int shifter_en_gpio;
	unsigned int cur_duty;
	u32 pwm_freq;
	u32 ldo_type;
	u32 ldo_voltage_uv;
	u32 target_level;
	u32 target_level_dbg;
	u32 target_speed;
	u32 real_speed;
	u32 adjust_cnt;
	u32 ldo_err_cnt;
	struct pwm_fan_speed_adjust_cfg adjust_cfg;
	struct pwm_fan_duty_speed duty_speed_map[PWM_FAN_LEVEL_MAX];
	struct delayed_work speed_dynamic_adjust_work;
	struct delayed_work speed_detect_req_work;
	struct delayed_work ldo_status_detect_work;
};

static const struct pwm_fan_speed_adjust_cfg default_speed_adjust_cfg = {
	.min_speed = 0,
	.max_speed = 40000,
	.speed_gap_th = 500,
	.max_adjust_cnt = 30,
	.min_duty = 0,
	.max_duty = 100,
};

static const struct pwm_fan_duty_speed default_duty_speed_map[PWM_FAN_LEVEL_MAX] = {
	{ 0, 0 },
	{ 51, 12000 },
	{ 65, 14000 },
	{ 76, 16000 },
	{ 98, 19800 },
};

static int pwm_fan_power_on(struct pwm_fan_ctx *ctx, bool on)
{
	int ret;

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return -EINVAL;
	}

	if (ctx->enabled == on) {
		mca_log_err("pwm_fan power mode no change\n");
		return 0;
	}

	if (!ctx->ldo) {
		mca_log_err("ldo regulator is NULL\n");
		return -EINVAL;
	}

	if (on) {
		ret = regulator_set_voltage(ctx->ldo, ctx->ldo_voltage_uv, INT_MAX);
		if (ret < 0) {
			mca_log_err("set ldo voltage failed\n");
			return ret;
		}
		ret = regulator_enable(ctx->ldo);
		if (ret < 0) {
			mca_log_err("regulator_enable failed\n");
			return ret;
		}
		mca_log_err("Power %s\n", "ON");
		ctx->enabled = true;
	} else {
		ret = regulator_disable(ctx->ldo);
		if (ret < 0) {
			mca_log_err("regulator_disable failed\n");
			return ret;
		}
		mca_log_err("Power %s\n", "OFF");
		ctx->enabled = false;
		ctx->real_speed = PWM_FAN_SPEED_NOT_READY;
	}

	return 0;
}

static int pwm_reg_config(struct pwm_fan_ctx *ctx, unsigned int duty_percent)
{
	struct pwm_state state;
	int ret;

	if (!ctx || !ctx->fan_support || !ctx->pwm) {
		mca_log_err("ctx is NULL or not support\n");
		return -EINVAL;
	}

	if (duty_percent > PWM_FAN_MAX_DUTY) {
		mca_log_err("Invalid duty_percent: %d, must be %d-%d\n",
			    duty_percent, 0, PWM_FAN_MAX_DUTY);
		return -EINVAL;
	}

	ctx->pwm_state.duty_cycle = (ctx->pwm_state.period * duty_percent) / PWM_FAN_MAX_DUTY;
	ctx->pwm_state.enabled = (duty_percent != 0);
	state = ctx->pwm_state;

	mca_log_err("[Set PWM] period=%llu duty=%llu enable=%d polarity=%d\n",
		    state.period, state.duty_cycle, state.enabled, state.polarity);

	ret = pwm_apply_state(ctx->pwm, &state);
	if (ret < 0) {
		mca_log_err("pwm_apply_state failed\n");
		return ret;
	}

	mca_log_err("[Set PWM AFTER] period=%llu duty=%llu enable=%d polarity=%d\n",
		    ctx->pwm->state.period, ctx->pwm->state.duty_cycle,
		    ctx->pwm->state.enabled, ctx->pwm->state.polarity);
	return 0;
}

static int __set_pwm(struct pwm_fan_ctx *ctx, unsigned long duty)
{
	int ret = 0;

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return -EINVAL;
	}

	mca_log_err("__set_pwm enter: duty=%lu, cur_duty=%lu, enabled=%d\n",
		    duty, (unsigned long)ctx->cur_duty, ctx->enabled);

	if (ctx->cur_duty == duty) {
		mca_log_err("pwm duty is same, no need to set\n");
		return 0;
	}

	if (duty != 0 && !ctx->enabled) {
		ret = pwm_fan_power_on(ctx, true);
		if (ret < 0) {
			mca_log_err("pwm_fan_power_on failed\n");
			return ret;
		}

		if (gpio_is_valid(ctx->shifter_en_gpio)) {
			gpio_set_value(ctx->shifter_en_gpio, 1);
			mca_log_err("enable gpio_shifter success\n");
		}

		ret = pwm_reg_config(ctx, 0);
		if (ret < 0) {
			mca_log_err("pre pwm_reg_config failed\n");
			return ret;
		}
		msleep(100);

		ret = pwm_reg_config(ctx, duty);
		if (ret < 0) {
			mca_log_err("pwm_reg_config failed\n");
			return ret;
		}
	} else if (duty == 0 && ctx->enabled) {
		ret = pwm_reg_config(ctx, 0);
		if (ret < 0) {
			mca_log_err("pwm_reg_config failed\n");
			return ret;
		}
		msleep(100);

		if (gpio_is_valid(ctx->shifter_en_gpio)) {
			gpio_set_value(ctx->shifter_en_gpio, 0);
			mca_log_err("set gpio_shifter_en = 0\n");
		}

		ret = pwm_fan_power_on(ctx, false);
		if (ret < 0) {
			mca_log_err("pwm_fan_power_on failed\n");
			return ret;
		}
	} else {
		ret = pwm_reg_config(ctx, duty);
		if (ret < 0) {
			mca_log_err("pwm_reg_config failed\n");
			return ret;
		}

		if (duty == 0 && gpio_is_valid(ctx->shifter_en_gpio)) {
			gpio_set_value(ctx->shifter_en_gpio, 0);
			mca_log_err("set gpio_shifter_en = 0\n");
		}
	}

	ctx->cur_duty = duty;
	mca_log_err("__set_pwm exit: new duty=%lu\n", duty);
	return 0;
}

static int set_pwm(struct pwm_fan_ctx *ctx, unsigned long duty)
{
	int ret;

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return -EINVAL;
	}

	mutex_lock(&ctx->lock);
	ret = __set_pwm(ctx, duty);
	mutex_unlock(&ctx->lock);

	return ret;
}

static int set_pwn_fan_target_level(struct pwm_fan_ctx *ctx, int level)
{
	int eff_level;
	int ret;

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return -EINVAL;
	}

	if (level >= 0 && level < PWM_FAN_LEVEL_MAX) {
		if (ctx->target_level_dbg != PWM_FAN_DBG_OFF) {
			mca_log_err("target_level_dbg active, target_level not set\n");
			return 0;
		}
		if (ctx->target_level == level) {
			mca_log_err("target_level is same, no need to set\n");
			return 0;
		}
		ctx->target_level = level;
		eff_level = level;
	} else if (level > PWM_FAN_DBG_OFF &&
		   level < PWM_FAN_DBG_OFF + PWM_FAN_LEVEL_MAX) {
		ctx->target_level_dbg = level;
		eff_level = level - PWM_FAN_DBG_OFF;
	} else if (level == PWM_FAN_DBG_OFF) {
		if (ctx->target_level_dbg == PWM_FAN_DBG_OFF) {
			mca_log_err("target_level_dbg is same, no need to set\n");
			return 0;
		}
		ctx->target_level_dbg = PWM_FAN_DBG_OFF;
		eff_level = ctx->target_level;
		if (eff_level >= PWM_FAN_LEVEL_MAX)
			return -EINVAL;
	} else {
		mca_log_err("target_level invalid\n");
		return 0;
	}

	ctx->target_speed = ctx->duty_speed_map[eff_level].speed;

	mutex_lock(&ctx->lock);
	if ((eff_level != 0) != ctx->enabled) {
		ctx->adjust_cnt = 0;
		ctx->ldo_err_cnt = 0;
		cancel_delayed_work_sync(&ctx->speed_detect_req_work);
		if (ctx->ldo_type == 1)
			cancel_delayed_work_sync(&ctx->ldo_status_detect_work);

		schedule_delayed_work(&ctx->speed_detect_req_work,
				      msecs_to_jiffies(1000));
		if (ctx->ldo_type == 1)
			schedule_delayed_work(&ctx->ldo_status_detect_work,
					      msecs_to_jiffies(2000));
	}
	mutex_unlock(&ctx->lock);

	ret = set_pwm(ctx, ctx->duty_speed_map[eff_level].duty);
	if (ret) {
		mca_log_err("setting speed_level failed!\n");
		return ret;
	}

	mca_log_err("level:%d[%d %d], duty:%d, speed:%d, en:%d\n",
		    eff_level, ctx->target_level, ctx->target_level_dbg,
		    ctx->duty_speed_map[eff_level].duty, ctx->target_speed,
		    ctx->enabled);

	cancel_delayed_work_sync(&ctx->speed_dynamic_adjust_work);
	if (ctx->enabled)
		schedule_delayed_work(&ctx->speed_dynamic_adjust_work,
				      msecs_to_jiffies(5000));

	return 0;
}

static ssize_t fan_sysfs_show(struct device *dev, struct device_attribute *attr,
			      char *buf);
static ssize_t fan_sysfs_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count);

static struct mca_sysfs_attr_info fan_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(fan_sysfs, 0444, FAN_SYSFS_SUPPORT, fan_support),
	mca_sysfs_attr_rw(fan_sysfs, 0664, FAN_SYSFS_PWM_DUTY, pwm_duty),
	mca_sysfs_attr_rw(fan_sysfs, 0664, FAN_SYSFS_TARGET_LEVEL, target_level),
	mca_sysfs_attr_rw(fan_sysfs, 0664, FAN_SYSFS_REAL_SPEED, real_speed),
};

#define FAN_SYSFS_ATTRS_SIZE	ARRAY_SIZE(fan_sysfs_field_tbl)

static struct attribute *fan_sysfs_attrs[FAN_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group fan_sysfs_attr_group = {
	.attrs = fan_sysfs_attrs,
};

static ssize_t fan_sysfs_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct pwm_fan_ctx *ctx = dev_get_drvdata(dev);
	const struct mca_hwid *hwid = mca_get_hwid_info();
	struct mca_sysfs_attr_info *attr_info;
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, fan_sysfs_field_tbl,
					  FAN_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (!ctx) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	switch (attr_info->sysfs_attr_name) {
	case FAN_SYSFS_SUPPORT:
		val = ctx->fan_support;
		if (hwid && hwid->product_name &&
		    !strcmp(hwid->product_name, "yanan"))
			val = 0;
		return scnprintf(buf, PAGE_SIZE, "%d\n", val);
	case FAN_SYSFS_PWM_DUTY:
		return scnprintf(buf, PAGE_SIZE, "%d\n", ctx->cur_duty);
	case FAN_SYSFS_TARGET_LEVEL:
		val = (ctx->target_level_dbg == PWM_FAN_DBG_OFF) ?
		      ctx->target_level : (ctx->target_level_dbg - PWM_FAN_DBG_OFF);
		return scnprintf(buf, PAGE_SIZE, "%d\n", val);
	case FAN_SYSFS_REAL_SPEED:
		return scnprintf(buf, PAGE_SIZE, "%d\n", ctx->real_speed);
	default:
		return 0;
	}
}

static ssize_t fan_sysfs_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct pwm_fan_ctx *ctx = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;
	int ret;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, fan_sysfs_field_tbl,
					  FAN_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (!ctx) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case FAN_SYSFS_PWM_DUTY:
		if (!ctx->fan_support) {
			mca_log_err("ctx is NULL or not support\n");
			return count;
		}
		val = clamp(val, 0, PWM_FAN_MAX_DUTY);
		if ((val != 0) != ctx->enabled) {
			ctx->ldo_err_cnt = 0;
			cancel_delayed_work_sync(&ctx->speed_detect_req_work);
			if (ctx->ldo_type == 1)
				cancel_delayed_work_sync(&ctx->ldo_status_detect_work);

			schedule_delayed_work(&ctx->speed_detect_req_work,
					      msecs_to_jiffies(1000));
			if (ctx->ldo_type == 1)
				schedule_delayed_work(&ctx->ldo_status_detect_work,
						      msecs_to_jiffies(2000));
		}
		ret = set_pwm(ctx, val);
		if (ret)
			mca_log_err("set pwm_duty failed!\n");
		break;
	case FAN_SYSFS_TARGET_LEVEL:
		if (!ctx->fan_support) {
			mca_log_err("ctx is NULL or not support\n");
			return count;
		}
		ret = set_pwn_fan_target_level(ctx, val);
		if (ret)
			mca_log_err("set target_level failed!\n");
		break;
	case FAN_SYSFS_REAL_SPEED:
		if (!ctx->fan_support) {
			mca_log_err("ctx is NULL or not support\n");
			return count;
		}
		ctx->real_speed = val;
		mca_log_err("set real_speed: %d\n", val);
		break;
	default:
		break;
	}

	return count;
}

static int fan_sysfs_create_group(struct device *dev)
{
	mca_sysfs_init_attrs(fan_sysfs_attrs, fan_sysfs_field_tbl,
			     FAN_SYSFS_ATTRS_SIZE);
	return mca_sysfs_create_link_group(SYSFS_DEV_5, "pwm_fan", dev,
					   &fan_sysfs_attr_group);
}

static void pwm_fan_cancel_work(struct pwm_fan_ctx *ctx)
{
	cancel_delayed_work_sync(&ctx->speed_dynamic_adjust_work);
	cancel_delayed_work_sync(&ctx->speed_detect_req_work);
	if (ctx->ldo_type == 1)
		cancel_delayed_work_sync(&ctx->ldo_status_detect_work);
}

static void speed_dynamic_adjust_work_func(struct work_struct *work)
{
	struct pwm_fan_ctx *ctx = container_of(work, struct pwm_fan_ctx,
					       speed_dynamic_adjust_work.work);
	static u32 last_target_speed;
	struct mca_event_notify_data n_data = { 0 };
	char event_buf[PWM_FAN_UEVENT_BUF_LEN] = { 0 };
	int speed_gap, step, new_duty;
	bool done;

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return;
	}

	if (!ctx->enabled) {
		mca_log_err("pwm fan is disabled\n");
		ctx->adjust_cnt = 0;
		return;
	}

	if (ctx->target_level_dbg == PWM_FAN_DBG_OFF && ctx->target_level == 0) {
		mca_log_err("target level is 0\n");
		ctx->adjust_cnt = 0;
		return;
	}

	if (ctx->real_speed == PWM_FAN_SPEED_NOT_READY) {
		mca_log_err("speed detection is not ready, waiting...\n");
		schedule_delayed_work(&ctx->speed_dynamic_adjust_work,
				      msecs_to_jiffies(1000));
		return;
	}

	if (ctx->real_speed < ctx->adjust_cfg.min_speed ||
	    ctx->real_speed > ctx->adjust_cfg.max_speed) {
		mca_log_err("real speed is out of range, report it\n");
		strscpy(event_buf, "MCA_FAN_ERROR_INFO=SPEED_OUT_OF_RANGE",
			sizeof(event_buf));
		n_data.event = event_buf;
		n_data.event_len = strlen(event_buf);
		mca_event_report_uevent(&n_data);
		return;
	}

	if (last_target_speed != ctx->target_speed) {
		mca_log_err("target speed changed, reset counter\n");
		ctx->adjust_cnt = 0;
		last_target_speed = ctx->target_speed;
	}

	speed_gap = (int)ctx->real_speed - (int)ctx->target_speed;
	if (speed_gap > (int)ctx->adjust_cfg.speed_gap_th) {
		step = -1;
		ctx->adjust_cnt++;
		done = false;
	} else if (speed_gap < -(int)ctx->adjust_cfg.speed_gap_th) {
		step = 1;
		ctx->adjust_cnt++;
		done = false;
	} else {
		step = 0;
		ctx->adjust_cnt = 0;
		done = true;
	}

	new_duty = clamp_t(int, (int)ctx->cur_duty + step,
			   ctx->adjust_cfg.min_duty, ctx->adjust_cfg.max_duty);

	if (ctx->adjust_cnt >= ctx->adjust_cfg.max_adjust_cnt) {
		mca_log_err("speed adjust failed, report it\n");
		strscpy(event_buf, "MCA_FAN_ERROR_INFO=SPEED_ADJUST_FAIL",
			sizeof(event_buf));
		n_data.event = event_buf;
		n_data.event_len = strlen(event_buf);
		mca_event_report_uevent(&n_data);
		return;
	}

	mca_log_err("speed_gap:%d[%d %d], adjust:%d[%d->%d]\n",
		    speed_gap, ctx->target_speed, ctx->real_speed,
		    ctx->adjust_cnt, ctx->cur_duty, new_duty);

	if (new_duty != (int)ctx->cur_duty)
		set_pwm(ctx, new_duty);

	if (!done)
		schedule_delayed_work(&ctx->speed_dynamic_adjust_work,
				      msecs_to_jiffies(2000));
}

static void speed_detect_req_work_func(struct work_struct *work)
{
	struct pwm_fan_ctx *ctx = container_of(work, struct pwm_fan_ctx,
					       speed_detect_req_work.work);
	struct mca_event_notify_data n_data = { 0 };
	char event_buf[PWM_FAN_UEVENT_BUF_LEN] = { 0 };

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return;
	}

	if (ctx->target_level_dbg == PWM_FAN_DBG_OFF &&
	    ctx->target_level == 0 && !ctx->enabled)
		strscpy(event_buf, "MCA_FAN_ENABLE=0", sizeof(event_buf));
	else
		strscpy(event_buf, "MCA_FAN_ENABLE=1", sizeof(event_buf));

	n_data.event = event_buf;
	n_data.event_len = strlen(event_buf);
	mca_event_report_uevent(&n_data);
}

static void ldo_status_detect_work_func(struct work_struct *work)
{
	struct pwm_fan_ctx *ctx = container_of(work, struct pwm_fan_ctx,
					       ldo_status_detect_work.work);
	struct mca_event_notify_data n_data = { 0 };
	char event_buf[PWM_FAN_UEVENT_BUF_LEN] = { 0 };
	unsigned int flags;

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return;
	}

	if (!ctx->enabled) {
		mca_log_err("pwm fan is disabled\n");
		ctx->ldo_err_cnt = 0;
		return;
	}

	if (ctx->target_level_dbg == PWM_FAN_DBG_OFF && ctx->target_level == 0) {
		mca_log_err("target level is 0\n");
		ctx->ldo_err_cnt = 0;
		return;
	}

	flags = regulator_get_mode(ctx->ldo);
	mca_log_err("ldo_error flags:%d, cnt:%d\n", flags, ctx->ldo_err_cnt);
	if (flags) {
		ctx->ldo_err_cnt++;
		strscpy(event_buf, "MCA_FAN_ERROR_INFO=FAN_LDO_ERROR",
			sizeof(event_buf));
		n_data.event = event_buf;
		n_data.event_len = strlen(event_buf);
		mca_event_report_uevent(&n_data);
	}

	if (ctx->ldo_err_cnt <= 2)
		schedule_delayed_work(&ctx->ldo_status_detect_work,
				      msecs_to_jiffies(2000));
}

static int pwm_fan_ldo_notify(struct notifier_block *nb, unsigned long event,
			      void *data)
{
	struct pwm_fan_ctx *ctx = container_of(nb, struct pwm_fan_ctx, ldo_nb);
	struct mca_event_notify_data n_data = { 0 };
	char event_buf[PWM_FAN_UEVENT_BUF_LEN] = { 0 };

	if (!ctx || !ctx->fan_support) {
		mca_log_err("ctx is NULL or not support\n");
		return -EINVAL;
	}

	mca_log_err("get ldo event: %lu\n", event);
	if (event == REGULATOR_EVENT_OVER_CURRENT) {
		cancel_delayed_work_sync(&ctx->speed_dynamic_adjust_work);
		ctx->target_level_dbg = PWM_FAN_DBG_OFF;
		ctx->real_speed = PWM_FAN_SPEED_NOT_READY;
		set_pwn_fan_target_level(ctx, 0);

		strscpy(event_buf, "MCA_FAN_ERROR_INFO=FAN_LDO_OCP",
			sizeof(event_buf));
		n_data.event = event_buf;
		n_data.event_len = strlen(event_buf);
		mca_event_report_uevent(&n_data);
	}

	return NOTIFY_OK;
}

static int pwm_fan_ldo_init(struct pwm_fan_ctx *ctx)
{
	int ret;

	if (!of_find_property(ctx->dev->of_node, "ldo-supply", NULL)) {
		mca_log_err("Failed to get ldo-supply cfg\n");
		return -EINVAL;
	}

	ctx->ldo = devm_regulator_get(ctx->dev, "ldo");
	if (IS_ERR(ctx->ldo)) {
		ret = PTR_ERR(ctx->ldo);
		mca_log_err("Failed to get ldo regulator: %d\n", ret);
		ctx->ldo = NULL;
		return ret;
	}

	ctx->ldo_nb.notifier_call = pwm_fan_ldo_notify;
	ret = devm_regulator_register_notifier(ctx->ldo, &ctx->ldo_nb);
	if (ret) {
		mca_log_err("Failed to register ldo notifier: %d\n", ret);
		return ret;
	}

	if (regulator_is_enabled(ctx->ldo)) {
		mca_log_err("ldo is on, need to turn off\n");
		ret = regulator_disable(ctx->ldo);
		if (ret)
			mca_log_err("Failed to disable ldo: %d\n", ret);
		msleep(10);
	}

	ctx->enabled = regulator_is_enabled(ctx->ldo) != 0;
	mca_log_err("ldo is %s\n", ctx->enabled ? "on" : "off");
	return 0;
}

static int pwm_fan_support_check(struct pwm_fan_ctx *ctx)
{
	if (!ctx || !ctx->dev) {
		mca_log_err("ctx or dev is NULL\n");
		return -EINVAL;
	}

	if (!ctx->dev->of_node) {
		mca_log_err("device node missing\n");
		return -EINVAL;
	}

	ctx->fan_support = true;
	return 0;
}

static void pwm_fan_parse_dt(struct pwm_fan_ctx *ctx)
{
	struct device_node *np = ctx->dev->of_node;
	int count;

	if (!np) {
		mca_log_err("ctx or node is NULL\n");
		return;
	}

	mca_parse_dts_u32(np, "pwm-freq", &ctx->pwm_freq, PWM_FAN_DEFAULT_FREQ);
	if (!ctx->pwm_freq)
		ctx->pwm_freq = PWM_FAN_DEFAULT_FREQ;

	ctx->pwm_state.period = (1000000000U + ctx->pwm_freq / 2) / ctx->pwm_freq;
	ctx->pwm_state.duty_cycle = 0;
	ctx->pwm_state.enabled = false;
	mca_log_info("pwm freq=%u Hz, period=%llu ns\n",
		     ctx->pwm_freq, ctx->pwm_state.period);

	mca_parse_dts_u32(np, "ldo-type", &ctx->ldo_type, 0);
	mca_log_info("ldo_type=%u\n", ctx->ldo_type);

	mca_parse_dts_u32(np, "ldo-voltage-microvolt", &ctx->ldo_voltage_uv,
			  PWM_FAN_DEFAULT_LDO_UV);
	mca_log_info("ldo_voltage_uv=%u uV\n", ctx->ldo_voltage_uv);

	count = mca_parse_dts_u32_count(np, "speed_adjust_cfg", 1, 6);
	if (count >= 1) {
		mca_parse_dts_u32_array(np, "speed_adjust_cfg",
					(u32 *)&ctx->adjust_cfg, count);
	} else {
		ctx->adjust_cfg = default_speed_adjust_cfg;
		mca_log_err("speed_adjust_cfg not found, using default values\n");
	}

	count = mca_parse_dts_u32_count(np, "duty_speed_map", PWM_FAN_LEVEL_MAX, 2);
	if (count >= 1) {
		mca_parse_dts_u32_array(np, "duty_speed_map",
					(u32 *)ctx->duty_speed_map, count);
	} else {
		memcpy(ctx->duty_speed_map, default_duty_speed_map,
		       sizeof(ctx->duty_speed_map));
		mca_log_err("duty_speed_map not found, using default values\n");
	}
}

static int pwm_fan_gpio_init(struct pwm_fan_ctx *ctx)
{
	int ret;

	ctx->shifter_en_gpio = of_get_named_gpio(ctx->dev->of_node, "shifter_en", 0);
	if (ctx->shifter_en_gpio < 0) {
		mca_log_err("Invalid GPIO_SHIFTER_EN: %d\n", ctx->shifter_en_gpio);
		return ctx->shifter_en_gpio;
	}

	ret = devm_gpio_request_one(ctx->dev, ctx->shifter_en_gpio, 0, "shifter_en");
	if (ret) {
		mca_log_err("Failed to request GPIO_SHIFTER_EN: %d\n", ret);
		return ret;
	}

	ret = gpio_direction_output(ctx->shifter_en_gpio, 0);
	if (ret) {
		mca_log_err("Failed to set GPIO_SHIFTER_EN as output: %d\n", ret);
		return ret;
	}

	mca_log_err("GPIO_SHIFTER_EN set as output with initial value 0\n");
	return 0;
}

static void pwm_fan_cleanup(struct platform_device *pdev)
{
	struct pwm_fan_ctx *ctx = platform_get_drvdata(pdev);

	if (ctx)
		pwm_fan_cancel_work(ctx);

	mca_sysfs_remove_link_group(SYSFS_DEV_5, "pwm_fan", &pdev->dev,
				    &fan_sysfs_attr_group);

	if (!ctx) {
		mca_log_err("ctx is NULL\n");
		return;
	}

	if (ctx->fan_support)
		pwm_fan_power_on(ctx, false);
}

static int pwm_fan_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct pwm_fan_ctx *ctx;
	int ret;

	mca_log_err("enter pwm_fan_probe\n");

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx) {
		mca_log_err("failed to allocate memory\n");
		return -ENOMEM;
	}

	ctx->dev = dev;
	ctx->target_level_dbg = PWM_FAN_DBG_OFF;
	ctx->real_speed = PWM_FAN_SPEED_NOT_READY;
	ctx->ldo_err_cnt = 0;
	mutex_init(&ctx->lock);
	platform_set_drvdata(pdev, ctx);

	if (!np) {
		mca_log_err("device tree node missing\n");
		return -EINVAL;
	}

	ret = strscpy(ctx->name, np->name, sizeof(ctx->name));
	if (ret < 0) {
		mca_log_err("copy fan name failed\n");
		return ret;
	}

	ret = pwm_fan_support_check(ctx);
	if (ret) {
		mca_log_err("fan support check failed: %d\n", ret);
		return ret;
	}

	ctx->pwm = devm_fwnode_pwm_get(dev, of_fwnode_handle(np), NULL);
	if (IS_ERR(ctx->pwm)) {
		ret = PTR_ERR(ctx->pwm);
		mca_log_err("failed to get pwm: %d\n", ret);
		return ret;
	}

	pwm_fan_parse_dt(ctx);

	ret = pwm_fan_gpio_init(ctx);
	if (ret) {
		mca_log_err("pwm_fan_gpio_init failed: %d\n", ret);
		return ret;
	}

	ret = pwm_fan_ldo_init(ctx);
	if (ret) {
		mca_log_err("pwm_fan_ldo_init failed: %d\n", ret);
		return ret;
	}

	mca_log_err("[PWM INIT] period=%llu duty=%llu enable=%d polarity=%d\n",
		    ctx->pwm->state.period, ctx->pwm->state.duty_cycle,
		    ctx->pwm->state.enabled, ctx->pwm->state.polarity);

	ctx->cur_duty = 0;
	ret = pwm_reg_config(ctx, 0);
	if (ret)
		mca_log_err("Failed to configure PWM: %d\n", ret);

	INIT_DELAYED_WORK(&ctx->speed_dynamic_adjust_work,
			  speed_dynamic_adjust_work_func);
	INIT_DELAYED_WORK(&ctx->speed_detect_req_work,
			  speed_detect_req_work_func);
	if (ctx->ldo_type == 1)
		INIT_DELAYED_WORK(&ctx->ldo_status_detect_work,
				  ldo_status_detect_work_func);

	ret = fan_sysfs_create_group(dev);
	if (ret) {
		mca_log_err("failed to create sysfs group\n");
		pwm_fan_cancel_work(ctx);
		return ret;
	}

	mca_log_err("pwm_fan_probe successful\n");
	return 0;
}

static void pwm_fan_remove(struct platform_device *pdev)
{
	pwm_fan_cleanup(pdev);
}

static void pwm_fan_shutdown(struct platform_device *pdev)
{
	pwm_fan_cleanup(pdev);
}

static int pwm_fan_suspend(struct device *dev)
{
	return 0;
}

static int pwm_fan_resume(struct device *dev)
{
	return 0;
}

static SIMPLE_DEV_PM_OPS(pwm_fan_pm, pwm_fan_suspend, pwm_fan_resume);

static const struct of_device_id of_pwm_fan_match_device_table[] = {
	{ .compatible = "xm,xm-pwm-fan" },
	{ },
};
MODULE_DEVICE_TABLE(of, of_pwm_fan_match_device_table);

static struct platform_driver pwm_fan_driver = {
	.probe = pwm_fan_probe,
	.remove = pwm_fan_remove,
	.shutdown = pwm_fan_shutdown,
	.driver = {
		.name = "pwm-fan",
		.pm = &pwm_fan_pm,
		.of_match_table = of_pwm_fan_match_device_table,
	},
};
module_platform_driver(pwm_fan_driver);

MODULE_AUTHOR("linjiashuo <linjiashuo@xiaomi.com>");
MODULE_ALIAS("platform:pwm-fan");
MODULE_DESCRIPTION("PWM FAN driver");
MODULE_LICENSE("GPL");
