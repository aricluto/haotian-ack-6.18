int connector_antiburn_is_triggered(void);
// SPDX-License-Identifier: GPL-2.0
/*
 * mca_connector_antiburn.c
 *
 * connector antiburn driver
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

#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/gpio.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/err.h>
#include <linux/platform_device.h>
#include <linux/thermal.h>
#include <linux/ktime.h>
#include <linux/srcu.h>
#include <linux/math64.h>
#include "../mca_common/mca_log_lifecycle.h"
#include <mca/common/mca_event.h>
#include <mca/common/mca_log.h>
#include <mca/common/mca_parse_dts.h>
#include <mca/common/mca_sysfs.h>
#include <mca/common/mca_hwid.h>
#include <mca/common/mca_charge_mievent.h>
#include <mca/common/mca_workqueue.h>
#include <mca/platform/platform_buckchg_class.h>
#include <mca/protocol/protocol_class.h>
#include <mca/protocol/protocol_pd_class.h>
#include <mca/strategy/strategy_class.h>
#include "inc/mca_connector_antiburn.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_connector_antiburn"
#endif

#define CONNECTOR_ANTIBURN_WORK_INTERVAL_FAST 1000
#define CONNECTOR_ANTIBURN_WORK_INTERVAL_NORMAL 5000

#define CONNECTOR_ANTIBURN_TRIGGER_TEMP 65
#define CONNECTOR_ANTIBURN_RECHARGE_TEMP 55
#define CONNECTOR_ANTIBURN_TEMPERATURE_INCREASE_RATE 4
#define NTC_SCALE_TEMP 1000
#define COMBINED_SENSOR_BOARD_CONNECTOR_ANTIBURN_TRIGGER_TEMP 60
#define COMBINED_RATE_CONNECTOR_ANTIBURN_TRIGGER_TEMP 35
#define THERMAL_SENSOR_BOARD_TRIGGER_TEMP 50

#define VBUS_SENSE_DEFAULT_UV 6000000
#define VBUS_DISABLE_VOLT_UV 3600000
#define VBUS_UV_THRESHOLD 4100000
#define VBUS_DELAY_TIME 50
#define VBUS_SENSE_MAX_COUNT 5

static struct connector_antiburn __rcu *g_conn;
DEFINE_STATIC_SRCU(connector_srcu);
static DEFINE_MUTEX(connector_lock);

int connector_antiburn_is_triggered(void)
{
	struct connector_antiburn *conn;

	guard(srcu)(&connector_srcu);
	conn = srcu_dereference(g_conn, &connector_srcu);
	return conn ? READ_ONCE(conn->triggered) : 0;
}
EXPORT_SYMBOL(connector_antiburn_is_triggered);

static void connector_temp_uevent(int temp)
{
	char event[MCA_EVENT_NOTIFY_SIZE] = { 0 };
	int len = 0;
	struct mca_event_notify_data event_data;

	mca_log_info("connector temp uevent notify\n");

	len = snprintf(event, MCA_EVENT_NOTIFY_SIZE,
		       "POWER_SUPPLY_CONNECTOR_TEMP=%d", temp);
	event_data.event = event;
	event_data.event_len = len;
	mca_event_report_uevent(&event_data);
}

static void adapter_reset_vsafe0V_uevent(int is_reset_vsafe0V)
{
	char event[MCA_EVENT_NOTIFY_SIZE] = { 0 };
	int len = 0;
	struct mca_event_notify_data event_data;

	mca_log_info("adapter vbus drop 0V notify\n");

	len = snprintf(event, MCA_EVENT_NOTIFY_SIZE,
		       "POWER_SUPPLY_ADAPTER_RESET_VSAFE0V=%d",
		       is_reset_vsafe0V);
	event_data.event = event;
	event_data.event_len = len;
	mca_event_report_uevent(&event_data);
}

static void connector_ntc_alarm_uevent(int ntc_alarm)
{
	char event[MCA_EVENT_NOTIFY_SIZE] = { 0 };
	int len = 0;
	struct mca_event_notify_data event_data;

	mca_log_info("ntc alarm notify\n");

	len = snprintf(event, MCA_EVENT_NOTIFY_SIZE,
		       "POWER_SUPPLY_NTC_ALARM=%d", ntc_alarm);
	event_data.event = event;
	event_data.event_len = len;
	mca_event_report_uevent(&event_data);
}

static int connector_antiburn_get_temperature(struct connector_antiburn *conn,
					      int index)
{
	struct thermal_zone_device *tzd;
	int connector_temp = conn->support_elaboration_anti_strategy ? 25000 : 25;
	int ret;

	if (index < CONNECTOR_PROP_TEMP_1 || index >= CONNECTOR_PROP_TEMP_MAX) {
		mca_log_err("invaid ntc\n");
		return connector_temp;
	}

	if (conn->fake_connector_temp[index])
		return conn->fake_connector_temp[index];

	tzd = (index == CONNECTOR_PROP_TEMP_1) ? conn->tzd_conn :
						 conn->tzd_conn2;
	if (IS_ERR_OR_NULL(tzd))
		return conn->temperature[index];
	ret = thermal_zone_get_temp(tzd, &connector_temp);
	if (ret) {
		mca_log_err(
			"iio get temp error, index is %d, connector_temp is %d, ret is %d\n",
			index, connector_temp, ret);
		conn->adc_err_flag = true;
		return conn->temperature[index];
	}

	if (conn->adc_err_flag) {
		conn->adc_err_flag = false;
		conn->flag_restore = 1;
	}

	return conn->support_elaboration_anti_strategy ? connector_temp :
		connector_temp / NTC_SCALE_TEMP;
}

static int
connector_antiburn_get_temp_increase_rate(struct connector_antiburn *conn)
{
	ktime_t current_time, time_gap;
	s64 temp_gap, rate;
	int i;

	if (!conn->first_boot_flag) {
		conn->last_time = ktime_get();
		for (i = 0; i < CONNECTOR_PROP_TEMP_MAX; i++) {
			conn->last_connector_temp[i] = conn->temperature[i];
			conn->temp_increase_rate[i] = 0;
		}
		conn->first_boot_flag = true;
	}

	current_time = ktime_get();
	time_gap = ktime_to_ms(ktime_sub(current_time, conn->last_time));
	if (time_gap < 1) {
		mca_log_err(
			"timestamp is error, time_gap is %lld, current time is %lld, last time is %lld\n",
			time_gap, current_time, conn->last_time);
		return -1;
	}

	for (i = 0; i < CONNECTOR_PROP_TEMP_MAX; i++) {
		temp_gap = (s64)conn->temperature[i] - conn->last_connector_temp[i];
		rate = div64_s64(temp_gap * 1000, time_gap);
		conn->temp_increase_rate[i] = clamp_t(s64, rate, INT_MIN, INT_MAX);
		conn->last_connector_temp[i] = conn->temperature[i];
		if (conn->temp_increase_rate[i] >
			    conn->max_temp_increase_rate &&
		    conn->flag_restore) {
			conn->temp_increase_rate[i] = 0;
			conn->flag_restore = 0;
			mca_log_info(
				"temp_gap is %lld, current temp is %d, last temp is %d, temp increase rate is %d, index is %d\n",
				temp_gap, conn->temperature[i],
				conn->temperature[i],
				conn->temp_increase_rate[i], i);
		}
	}

	conn->last_time = current_time;
	return 0;
}

static void
connector_antiburn_ensure_vbus_sense5V(struct connector_antiburn *conn)
{
	int i;
	int bus_volt = 0;
	int real_type = XM_CHARGER_TYPE_UNKNOW;
	unsigned int data;

	for (i = 0; i < VBUS_SENSE_MAX_COUNT; i++) {
		protocol_class_get_adapter_type(ADAPTER_PROTOCOL_PD,
						&real_type);
		if (real_type == XM_CHARGER_TYPE_UNKNOW)
			protocol_class_get_adapter_type(ADAPTER_PROTOCOL_BC12,
							&real_type);
		mca_log_err("real_type is %d, bus_volt is %d\n", real_type,
			    bus_volt);
		switch (real_type) {
		case XM_CHARGER_TYPE_HVDCP2:
		case XM_CHARGER_TYPE_HVDCP3:
		case XM_CHARGER_TYPE_HVDCP3_B:
		case XM_CHARGER_TYPE_HVDCP3P5:
			platform_class_buckchg_ops_get_bus_volt(
				MAIN_BUCK_CHARGER, &bus_volt);
			if (bus_volt < VBUS_SENSE_DEFAULT_UV)
				return;
			msleep(200);
			break;
		case XM_CHARGER_TYPE_PD:
		case XM_CHARGER_TYPE_PD_VERIFY:
		case XM_CHARGER_TYPE_PPS:
			protocol_class_pd_request_vdm_cmd(
				TYPEC_PORT_0, USBPD_UVDM_RESET_VSAFE0V, &data,
				0);
			msleep(200);
			platform_class_buckchg_ops_get_bus_volt(
				MAIN_BUCK_CHARGER, &bus_volt);
			if (bus_volt < VBUS_SENSE_DEFAULT_UV) {
				if (bus_volt < VBUS_DISABLE_VOLT_UV) {
					conn->is_reset_vsafe0V = 1;
					adapter_reset_vsafe0V_uevent(
						conn->is_reset_vsafe0V);
				}
				return;
			}
			break;
		default:
			return;
		}
	}
}

static bool connector_antiburn_v2_should_trigger(struct connector_antiburn *conn,
	int connector_temp)
{
	bool thermal_trigger;

	if (conn->triggered || conn->disable_antiburn)
		return false;
	if (connector_temp >= 75000)
		return true;

	thermal_trigger = connector_temp >= conn->trigger_temp ||
		(connector_temp >= conn->comb_sensorboard_con_trigger_temp &&
		 conn->thermal_board_temp <= conn->max_thermal_board_temp) ||
		(conn->temperature[0] >= conn->comb_rate_conn_trigger_temp &&
		 conn->temp_increase_rate[0] >= conn->max_temp_increase_rate) ||
		(conn->temperature[1] >= conn->comb_rate_conn_trigger_temp &&
		 conn->temp_increase_rate[1] >= conn->max_temp_increase_rate);
	return thermal_trigger && (conn->cid_status || conn->usb_online);
}

static bool connector_antiburn_v2_should_recover(struct connector_antiburn *conn)
{
	return conn->temperature[0] < conn->recharge_temp &&
		conn->temperature[1] < conn->recharge_temp &&
		conn->temp_increase_rate[0] < conn->max_temp_increase_rate &&
		conn->temp_increase_rate[1] < conn->max_temp_increase_rate &&
		conn->triggered && !conn->otg_plugin_status && !conn->cid_status;
}

static void connector_antiburn_v2_update_interval(struct connector_antiburn *conn)
{
	if (conn->otg_plugin_status || conn->usb_online == 1 || conn->cid_status ||
	    conn->temperature[0] >= 55000 || conn->temperature[1] >= 55000) {
		conn->not_attached_count = 0;
		conn->monitor_interval = CONNECTOR_ANTIBURN_WORK_INTERVAL_FAST;
	} else if (conn->not_attached_count++ >= 5) {
		conn->monitor_interval = CONNECTOR_ANTIBURN_WORK_INTERVAL_NORMAL;
	} else {
		conn->monitor_interval = CONNECTOR_ANTIBURN_WORK_INTERVAL_FAST;
	}
}

static void connector_antiburn_check_status(struct connector_antiburn *conn)
{
	int connector_temp;
	int temp_increase_rate;
	int bus_volt = 0;
	int real_type = XM_CHARGER_TYPE_UNKNOW;
	unsigned int data;
	bool should_trigger, should_recover;

	connector_temp = max(conn->temperature[0], conn->temperature[1]);
	if (conn->support_elaboration_anti_strategy)
		connector_temp = max(connector_temp, 25000);
	else if (connector_temp < 26)
		connector_temp = 25;
	/* rate of whichever sensor is currently the hotter one */
	temp_increase_rate = (conn->temperature[0] < conn->temperature[1]) ?
				     conn->temp_increase_rate[1] :
				     conn->temp_increase_rate[0];

	protocol_class_pd_get_otg_plugin_status(TYPEC_PORT_0,
						&conn->otg_plugin_status);
	platform_class_buckchg_ops_get_online(MAIN_BUCK_CHARGER,
					      &conn->usb_online);
	protocol_class_pd_get_cid_status(TYPEC_PORT_0, &conn->cid_status);

	mca_log_info(
		"connector_temp:%d triggered:%d, cid_status:%d, otg_plugin_status: %d, usb_online:%d\n",
		connector_temp, conn->triggered, conn->cid_status,
		conn->otg_plugin_status, conn->usb_online);

	if (conn->support_elaboration_anti_strategy) {
		should_trigger = connector_antiburn_v2_should_trigger(conn, connector_temp);
		should_recover = connector_antiburn_v2_should_recover(conn);
	} else {
		should_trigger = (connector_temp >= conn->trigger_temp ||
			(connector_temp >= conn->comb_sensorboard_con_trigger_temp &&
			 conn->thermal_board_temp <= conn->max_thermal_board_temp) ||
			(connector_temp >= conn->comb_rate_conn_trigger_temp &&
			 temp_increase_rate >= conn->max_temp_increase_rate)) &&
			!conn->triggered && !conn->disable_antiburn &&
			(conn->cid_status || conn->usb_online);
		should_recover = connector_temp < conn->recharge_temp &&
			temp_increase_rate < conn->max_temp_increase_rate &&
			conn->triggered && !conn->otg_plugin_status && !conn->cid_status;
	}

	if (should_trigger) {
		mca_log_err(
			"triggering antiburn conn->usb_online is %d, conn->otg_plugin_status is %d\n",
			conn->usb_online, conn->otg_plugin_status);
		mca_log_err(
			"usb_online: %d, otg_plugin_status: %d, conn_therm: %d/%d, temp_increase_rate: %d, thermal_board_temp: %d\n",
			conn->usb_online, conn->otg_plugin_status,
			conn->temperature[0], conn->temperature[1],
			temp_increase_rate, conn->thermal_board_temp);
		conn->triggered = 1;
		conn->ntc_alarm = 1;
		connector_temp_uevent(connector_temp * 10);
		connector_ntc_alarm_uevent(conn->ntc_alarm);

		protocol_class_get_adapter_type(ADAPTER_PROTOCOL_PD,
						&real_type);
		if (conn->support_elaboration_anti_strategy &&
		    real_type == XM_CHARGER_TYPE_UNKNOW)
			protocol_class_get_adapter_type(ADAPTER_PROTOCOL_BC12, &real_type);
		if (real_type == XM_CHARGER_TYPE_PD ||
		    real_type == XM_CHARGER_TYPE_PD_VERIFY ||
		    real_type == XM_CHARGER_TYPE_PPS) {
			protocol_class_pd_request_vdm_cmd(
				TYPEC_PORT_0, USBPD_UVDM_RESET_VSAFE0V, &data,
				0);
			msleep(VBUS_DELAY_TIME);
			mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,
					       MCA_EVENT_CONN_ANTIBURN_CHANGE,
					       NULL);
			mca_charge_mievent_report(
				CHARGE_DFX_ANTI_BURN_TRIGGERED, &connector_temp,
				1);
			msleep(200);
			connector_antiburn_ensure_vbus_sense5V(conn);
			platform_class_buckchg_ops_get_bus_volt(
				MAIN_BUCK_CHARGER, &bus_volt);
			if (bus_volt < VBUS_DISABLE_VOLT_UV) {
				conn->is_reset_vsafe0V = 1;
				adapter_reset_vsafe0V_uevent(
					conn->is_reset_vsafe0V);
			}
		} else {
			mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,
					       MCA_EVENT_CONN_ANTIBURN_CHANGE,
					       NULL);
			mca_charge_mievent_report(
				CHARGE_DFX_ANTI_BURN_TRIGGERED, &connector_temp,
				1);
			msleep(200);
			connector_antiburn_ensure_vbus_sense5V(conn);
		}

		if (conn->otg_plugin_status)
			platform_class_buckchg_ops_set_boost_enable(
				MAIN_BUCK_CHARGER,
				(conn->en_src << 16) |
					(conn->otg_boost_src << 8));

		if (conn->support_hw_antiburn) {
			gpiod_direction_output_raw(
				gpio_to_desc(conn->mos_ctrl_gpio), 1);
			mca_log_err("triggering hw anti burn\n");
			msleep(VBUS_DELAY_TIME);
			platform_class_buckchg_ops_get_bus_volt(
				MAIN_BUCK_CHARGER, &bus_volt);
			if (bus_volt >= VBUS_UV_THRESHOLD)
				mca_charge_mievent_report(
					CHARGE_DFX_ANTIBURN_ERR, NULL, 0);
		}
	} else if (should_recover) {
		conn->triggered = 0;
		conn->is_reset_vsafe0V = 0;
		mca_log_err(
			"recovery antiburn conn->usb_online is %d, conn->otg_plugin_status is %d, conn->cid_status is %d\n",
			conn->usb_online, conn->otg_plugin_status,
			conn->cid_status);
		connector_temp_uevent(connector_temp * 10);
		adapter_reset_vsafe0V_uevent(conn->is_reset_vsafe0V);
		if (conn->support_hw_antiburn) {
			gpiod_direction_output_raw(
				gpio_to_desc(conn->mos_ctrl_gpio), 0);
			mca_log_err("close hw anti burn\n");
		}
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,
				       MCA_EVENT_CONN_ANTIBURN_CHANGE, NULL);
		mca_charge_mievent_set_state(MIEVENT_STATE_END,
					     CHARGE_DFX_ANTI_BURN_TRIGGERED);
	}

	if (conn->ntc_alarm == 1 && conn->cid_status == 0) {
		conn->ntc_alarm = 0;
		connector_temp_uevent(connector_temp * 10);
		connector_ntc_alarm_uevent(conn->ntc_alarm);
	}

	if (conn->support_elaboration_anti_strategy)
		connector_antiburn_v2_update_interval(conn);
	else if (conn->otg_plugin_status || conn->usb_online == 1)
		conn->monitor_interval = CONNECTOR_ANTIBURN_WORK_INTERVAL_FAST;
	else
		conn->monitor_interval =
			CONNECTOR_ANTIBURN_WORK_INTERVAL_NORMAL;
}

static void connector_antiburn_queue(struct connector_antiburn *conn,
				     unsigned long delay)
{
	unsigned long flags;

	spin_lock_irqsave(&conn->work_lock, flags);
	if (!conn->stopping)
		mca_queue_delayed_work(&conn->monitor_work, delay);
	spin_unlock_irqrestore(&conn->work_lock, flags);
}

static void connector_antiburn_monitor_workfunc(struct work_struct *work)
{
	struct connector_antiburn *conn = container_of(
		work, struct connector_antiburn, monitor_work.work);
	int interval = conn->monitor_interval;
	int i;

	for (i = 0; i < CONNECTOR_PROP_TEMP_MAX; i++)
		conn->temperature[i] =
			connector_antiburn_get_temperature(conn, i);
	connector_antiburn_get_temp_increase_rate(conn);
	connector_antiburn_check_status(conn);
	if (conn->support_elaboration_anti_strategy)
		interval = conn->monitor_interval;

	connector_antiburn_queue(conn, msecs_to_jiffies(interval));
}

static int
connector_antiburn_mos_ctrl_gpio_init(struct connector_antiburn *conn)
{
	int ret;

	conn->mos_ctrl_gpio =
		of_get_named_gpio(conn->dev->of_node, "mos-ctrl-gpio", 0);
	if (conn->mos_ctrl_gpio < 0)
		mca_log_err("failed to parse mos ctrl gpio\n");

	ret = devm_gpio_request_one(conn->dev, conn->mos_ctrl_gpio, 0, "mos-ctrl-gpio");
	if (ret) {
		mca_log_err(
			"unable to request antiburn mos ctrl gpio ret is %d\n",
			ret);
		return ret;
	}

	ret = gpiod_direction_output_raw(gpio_to_desc(conn->mos_ctrl_gpio), 0);
	if (ret) {
		mca_log_err("unable to set direction for pmic gpio\n");
		return ret;
	}

	return 0;
}

static int connector_antiburn_gpio_init(struct connector_antiburn *conn)
{
	mca_log_info("Hw antiburn init gpio\n");

	if (!conn->support_hw_antiburn) {
		mca_log_info("No gpio config\n");
		return 0;
	}

	return connector_antiburn_mos_ctrl_gpio_init(conn);
}

static void connector_antiburn_parse_dt(struct connector_antiburn *conn)
{
	struct device_node *np = conn->dev->of_node;
	int scale;

	mca_parse_dts_u32(np, "support_elaboration_anti_strategy",
			  &conn->support_elaboration_anti_strategy, 0);
	scale = conn->support_elaboration_anti_strategy ? NTC_SCALE_TEMP : 1;

	mca_parse_dts_u32(np, "trigger_temp", &conn->trigger_temp,
			  CONNECTOR_ANTIBURN_TRIGGER_TEMP * scale);
	mca_parse_dts_u32(np, "recharge_temp", &conn->recharge_temp,
			  CONNECTOR_ANTIBURN_RECHARGE_TEMP * scale);
	mca_parse_dts_u32(np, "support_soft_antiburn",
			  &conn->support_soft_antiburn, 1);
	mca_parse_dts_u32(np, "support_hw_antiburn", &conn->support_hw_antiburn,
			  1);
	mca_parse_dts_u32(np, "use_double_ntc", &conn->use_double_ntc, 0);
	mca_parse_dts_u32(np, "antiburn_otg_detect", &conn->otg_detect_en, 1);
	mca_parse_dts_u32(np, "monitor_interval", &conn->monitor_interval,
			  CONNECTOR_ANTIBURN_WORK_INTERVAL_FAST);
	mca_parse_dts_u32(np, "max_temp_increase_rate",
			  &conn->max_temp_increase_rate,
			  CONNECTOR_ANTIBURN_TEMPERATURE_INCREASE_RATE * scale);
	mca_parse_dts_string(np, "thermal-zone-name", &conn->thermal_zone_name);
	mca_parse_dts_string(np, "thermal-zone-name2",
			     &conn->thermal_zone_name2);
	mca_parse_dts_u32(
		np, "comb_sensorboard_con_trigger_temp",
		&conn->comb_sensorboard_con_trigger_temp,
		COMBINED_SENSOR_BOARD_CONNECTOR_ANTIBURN_TRIGGER_TEMP * scale);
	mca_parse_dts_u32(np, "comb_rate_conn_trigger_temp",
			  &conn->comb_rate_conn_trigger_temp,
			  COMBINED_RATE_CONNECTOR_ANTIBURN_TRIGGER_TEMP * scale);
	mca_parse_dts_u32(np, "max_thermal_board_temp",
			  &conn->max_thermal_board_temp,
			  THERMAL_SENSOR_BOARD_TRIGGER_TEMP);
	mca_parse_dts_u32(np, "otg_boost_src", &conn->otg_boost_src,
			  EXTERNAL_BOOST);
	mca_parse_dts_u32(np, "en_src", &conn->en_src, OTG_EN_BOOST);
	conn->support_base_flip =
		of_property_read_bool(np, "support-base-flip");
}

static ssize_t antiburn_sysfs_show(struct device *dev,
				   struct device_attribute *attr, char *buf);
static ssize_t antiburn_sysfs_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count);

struct mca_sysfs_attr_info antiburn_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, CONNECTOR_PROP_TEMP_1,
			  connector_temp_1),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, CONNECTOR_PROP_TEMP_2,
			  connector_temp_2),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, CONNECTOR_PROP_RESET_VSAFE0V,
			  reset_vsafe0V),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, CONNECTOR_PROP_NTC_ALARM,
			  ntc_alarm),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, CONNECTOR_PROP_MOS_CTRL,
			  mos_ctrl),
};

#define ANTIBURN_SYSFS_ATTRS_SIZE ARRAY_SIZE(antiburn_sysfs_field_tbl)

static struct attribute *antiburn_sysfs_attrs[ANTIBURN_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group antiburn_sysfs_attr_group = {
	.attrs = antiburn_sysfs_attrs,
};

static ssize_t antiburn_sysfs_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	ssize_t count = 0;
	struct connector_antiburn *conn = dev_get_drvdata(dev);
	int temp;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name,
					  antiburn_sysfs_field_tbl,
					  ANTIBURN_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (!conn) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}
	switch (attr_info->sysfs_attr_name) {
	case CONNECTOR_PROP_TEMP_1:
	case CONNECTOR_PROP_TEMP_2:
		temp = connector_antiburn_get_temperature(
			       conn, attr_info->sysfs_attr_name);
		if (!conn->support_elaboration_anti_strategy)
			temp *= 10;
		count = scnprintf(buf, PAGE_SIZE, "%d\n", temp);
		break;
	case CONNECTOR_PROP_RESET_VSAFE0V:
		temp = conn->is_reset_vsafe0V;
		count = scnprintf(buf, PAGE_SIZE, "%d\n", temp);
		break;
	case CONNECTOR_PROP_NTC_ALARM:
		temp = conn->ntc_alarm;
		count = scnprintf(buf, PAGE_SIZE, "%d\n", temp);
		break;
	case CONNECTOR_PROP_MOS_CTRL:
		if (!conn->support_hw_antiburn) {
			mca_log_err("not support_hw_antiburn\n");
			return 0;
		}
		temp = gpiod_get_raw_value(gpio_to_desc(conn->mos_ctrl_gpio));
		mca_log_err("show mos_ctrl:%d\n", temp);
		count = scnprintf(buf, PAGE_SIZE, "%d\n", temp);
		break;
	default:
		break;
	}
	return count;
}

static ssize_t antiburn_sysfs_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *attr_info;
	struct connector_antiburn *conn = dev_get_drvdata(dev);
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name,
					  antiburn_sysfs_field_tbl,
					  ANTIBURN_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (!conn) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case CONNECTOR_PROP_TEMP_1:
	case CONNECTOR_PROP_TEMP_2:
		conn->fake_connector_temp[attr_info->sysfs_attr_name] =
			conn->support_elaboration_anti_strategy ? val : val / 10;
		mca_log_err("set the %d ntc = %d\n", attr_info->sysfs_attr_name,
			    val);
		cancel_delayed_work_sync(&conn->monitor_work);
		connector_antiburn_queue(conn, 0);
		break;
	case CONNECTOR_PROP_MOS_CTRL:
		if (!conn->support_hw_antiburn) {
			mca_log_err("not support_hw_antiburn\n");
			break;
		}
		if (val != 0 && val != 1)
			return -EINVAL;
		val = gpiod_direction_output_raw(gpio_to_desc(conn->mos_ctrl_gpio),
						 val);
		if (val)
			return val;
		mca_log_err("set mos_ctrl:%d\n", val);
		break;
	default:
		break;
	}

	return count;
}

static int antiburn_sysfs_create_group(struct device *dev)
{
	mca_sysfs_init_attrs(antiburn_sysfs_attrs, antiburn_sysfs_field_tbl,
			     ANTIBURN_SYSFS_ATTRS_SIZE);
	return mca_sysfs_create_link_group(SYSFS_DEV_5, "connector", dev,
					   &antiburn_sysfs_attr_group);
}

static int connector_antiburn_thermal_notifier_event(struct notifier_block *nb,
						     unsigned long chg_event,
						     void *val)
{
	struct connector_antiburn *conn =
		container_of(nb, struct connector_antiburn, thermal_board_nb);

	if (!val)
		return NOTIFY_DONE;

	switch (chg_event) {
	case MCA_EVENT_THERMAL_BOARD_TEMP_CHANGE:
		conn->thermal_board_temp = *(int *)val / NTC_SCALE_TEMP;
		mca_log_info("get thermal_board_temp: %d\n",
			     conn->thermal_board_temp);
		break;
	default:
		mca_log_info(
			"not supported thermal board notifier event: %lu\n",
			chg_event);
		break;
	}
	return NOTIFY_DONE;
}

static int connector_antiburn_debug_notifier_cb(struct notifier_block *nb,
						unsigned long chg_event,
						void *val)
{
	struct connector_antiburn *conn =
		container_of(nb, struct connector_antiburn, debug_nb);

	if (!val)
		return NOTIFY_DONE;

	switch (chg_event) {
	case MCA_EVENT_DEBUG_CTRL_DOUBLE85:
	case MCA_EVENT_DEBUG_CTRL_REMOVE_TEMP_LIMIT:
	case MCA_EVENT_DEBUG_CTRL_MEMORY_TEST:
		conn->disable_antiburn = *(int *)val;
		mca_log_info("debug[%lu] disable_antiburn: %d\n", chg_event,
			     conn->disable_antiburn);
		break;
	default:
		break;
	}
	return NOTIFY_DONE;
}

static int connector_antiburn_dump_log_head(void *data, char *buf, int size)
{
	return snprintf(buf, size, "port_temp port_temp1 shell_temp ");
}

static int connector_antiburn_dump_log_context(void *data, char *buf, int size)
{
	struct connector_antiburn *conn = (struct connector_antiburn *)data;
	int temp1;
	int temp2 = -1;

	if (!data)
		return snprintf(buf, size, "%-10d%-11d%-11d", -1, -1, -1);

	temp1 = connector_antiburn_get_temperature(conn, CONNECTOR_PROP_TEMP_1);
	if (conn->use_double_ntc)
		temp2 = connector_antiburn_get_temperature(
			conn, CONNECTOR_PROP_TEMP_2);

	return snprintf(buf, size, "%-10d%-11d%-11d", temp1, temp2,
			conn->thermal_board_temp);
}

static struct mca_log_charge_log_ops g_connector_antiburn_log_ops = {
	.dump_log_head = connector_antiburn_dump_log_head,
	.dump_log_context = connector_antiburn_dump_log_context,
};

static void connector_antiburn_cleanup(struct connector_antiburn *conn)
{
	unsigned long flags;

	if (conn->sysfs_registered)
		mca_sysfs_remove_link_group(SYSFS_DEV_5, "connector", conn->dev,
					    &antiburn_sysfs_attr_group);
	if (conn->log_registered)
		mca_log_charge_log_unregister(MCA_CHARGE_LOG_ID_USCP, conn);
	if (conn->thermal_registered)
		mca_event_block_notify_unregister(MCA_EVENT_TYPE_THERMAL_TEMP,
						  &conn->thermal_board_nb);
	if (conn->debug_registered)
		mca_event_block_notify_unregister(MCA_EVENT_TYPE_SUBPMIC_INFO,
						  &conn->debug_nb);
	mutex_lock(&connector_lock);
	if (rcu_access_pointer(g_conn) == conn)
		rcu_assign_pointer(g_conn, NULL);
	synchronize_srcu(&connector_srcu);
	mutex_unlock(&connector_lock);
	spin_lock_irqsave(&conn->work_lock, flags);
	conn->stopping = true;
	spin_unlock_irqrestore(&conn->work_lock, flags);
	cancel_delayed_work_sync(&conn->monitor_work);
}

static int connector_antiburn_probe(struct platform_device *pdev)
{
	struct connector_antiburn *conn;
	static int probe_cnt;
	const struct mca_hwid *hwid = mca_get_hwid_info();
	int ret = 0;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	if (hwid == NULL)
		return -ENOMEM;

	if (hwid->platform_version == 1 && hwid->major_version == 0 &&
	    hwid->minor_version == 1) {
		mca_log_err("Do not support antiburn in %s P%d.%d\n",
			    hwid->product_name, hwid->major_version,
			    hwid->minor_version);
		return 0;
	}

	conn = devm_kzalloc(&pdev->dev, sizeof(*conn), GFP_KERNEL);
	if (!conn) {
		mca_log_err("out of memory\n");
		return -ENOMEM;
	}
	conn->dev = &pdev->dev;
	platform_set_drvdata(pdev, conn);

	spin_lock_init(&conn->work_lock);
	INIT_DELAYED_WORK(&conn->monitor_work,
			  connector_antiburn_monitor_workfunc);
	connector_antiburn_parse_dt(conn);
	if (!conn->thermal_zone_name ||
	    (conn->use_double_ntc && !conn->thermal_zone_name2) ||
	    conn->monitor_interval <= 0) {
		ret = -EINVAL;
		goto err;
	}

	if (hwid->platform_version == 1 &&
	    (hwid->major_version == 0 ||
	     (hwid->major_version == 1 && hwid->minor_version == 0))) {
		conn->otg_boost_src = EXTERNAL_BOOST;
		mca_log_err("start to use external boost in O2\n");
	}

	ret = connector_antiburn_gpio_init(conn);
	if (ret) {
		mca_log_err("connector_antiburn_gpio_init failed, err is %d\n",
			    ret);
		goto err;
	}

	conn->tzd_conn = thermal_zone_get_zone_by_name(conn->thermal_zone_name);
	if (IS_ERR(conn->tzd_conn)) {
		mca_log_err("thermal zone get conn_therm failed\n");
		ret = -EPROBE_DEFER;
		goto err;
	}
	if (conn->use_double_ntc) {
		conn->tzd_conn2 =
			thermal_zone_get_zone_by_name(conn->thermal_zone_name2);
		if (IS_ERR(conn->tzd_conn2)) {
			mca_log_err("thermal zone get conn_therm2 failed\n");
			ret = -EPROBE_DEFER;
			goto err;
		}
	}

	conn->thermal_board_nb.notifier_call =
		connector_antiburn_thermal_notifier_event;
	ret = mca_event_block_notify_register(MCA_EVENT_TYPE_THERMAL_TEMP,
					      &conn->thermal_board_nb);
	if (ret)
		goto err;
	conn->thermal_registered = true;
	conn->debug_nb.notifier_call = connector_antiburn_debug_notifier_cb;
	ret = mca_event_block_notify_register(MCA_EVENT_TYPE_SUBPMIC_INFO,
					      &conn->debug_nb);
	if (ret)
		goto err;
	conn->debug_registered = true;
	mca_log_charge_log_register(MCA_CHARGE_LOG_ID_USCP,
				    &g_connector_antiburn_log_ops, conn);
	conn->log_registered = true;
	ret = antiburn_sysfs_create_group(conn->dev);
	if (ret)
		goto err;
	conn->sysfs_registered = true;

	mutex_lock(&connector_lock);
	rcu_assign_pointer(g_conn, conn);
	mutex_unlock(&connector_lock);
	connector_antiburn_queue(conn, msecs_to_jiffies(conn->monitor_interval));

	mca_log_err("probe OK\n");
	return 0;
err:
	connector_antiburn_cleanup(conn);
	platform_set_drvdata(pdev, NULL);
	return ret;
}

static const struct of_device_id match_table[] = {
	{ .compatible = "xiaomi,connector_antiburn" },
	{},
};

static void connector_antiburn_remove(struct platform_device *pdev)
{
	struct connector_antiburn *conn = platform_get_drvdata(pdev);

	if (conn)
		connector_antiburn_cleanup(conn);
	platform_set_drvdata(pdev, NULL);
}

static void connector_antiburn_shutdown(struct platform_device *pdev)
{
}

static struct platform_driver connector_antiburn_driver = {
	.driver = {
		.owner = THIS_MODULE,
		.name = "connector_antiburn",
		.of_match_table = match_table,
	},
	.probe = connector_antiburn_probe,
	.remove = connector_antiburn_remove,
	.shutdown = connector_antiburn_shutdown,
};

static int __init connector_antiburn_init(void)
{
	return platform_driver_register(&connector_antiburn_driver);
}
module_init(connector_antiburn_init);

static void __exit connector_antiburn_exit(void)
{
	platform_driver_unregister(&connector_antiburn_driver);
}
module_exit(connector_antiburn_exit);

MODULE_DESCRIPTION("Connector antiburn");
MODULE_AUTHOR("muxinyi1@xiaomi.com");
MODULE_LICENSE("GPL v2");
