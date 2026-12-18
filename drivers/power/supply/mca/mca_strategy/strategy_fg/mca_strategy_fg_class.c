// SPDX-License-Identifier: GPL-2.0
/*
 *mca_strategy_fg_class.c
 *
 * mca fuelgauge strategy class driver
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
#include <linux/module.h>
#include <linux/cleanup.h>
#include <linux/srcu.h>
#include <linux/platform_device.h>
#include <mca/strategy/strategy_fg_class.h>
#include "inc/mca_strategy_fg_lifecycle.h"

static struct strategy_fg_class_info g_stg_fg_class_info;
static struct strategy_fg_class_info __rcu *fg_active;
static DEFINE_MUTEX(fg_writer_lock);
DEFINE_STATIC_SRCU(fg_srcu);
DEFINE_CLASS(fg_read, int, srcu_read_unlock(&fg_srcu, _T),
	     srcu_read_lock(&fg_srcu), void);

static struct strategy_fg_class_ops *strategy_fg_class_get_ops(void)
{
	struct strategy_fg_class_info *info = srcu_dereference(fg_active, &fg_srcu);

	return info ? info->ops : NULL;
}

#define is_invalid_ops(name) \
	(!strategy_fg_class_get_ops() || !(g_stg_fg_class_info.ops->name))
#define strategy_fg_class_ops_no_para(name) \
	(g_stg_fg_class_info.ops->name(g_stg_fg_class_info.data))
#define strategy_fg_class_ops_with_one_para(name, para1) \
	(g_stg_fg_class_info.ops->name(g_stg_fg_class_info.data, para1))

int strategy_class_fg_ops_register(void *data,
				   struct strategy_fg_class_ops *ops)
{
	guard(mutex)(&fg_writer_lock);

	if (!ops)
		return -1;
	if (rcu_access_pointer(fg_active))
		return -EBUSY;
	g_stg_fg_class_info.data = data;
	g_stg_fg_class_info.ops = ops;
	rcu_assign_pointer(fg_active, &g_stg_fg_class_info);

	return 0;
}
EXPORT_SYMBOL(strategy_class_fg_ops_register);

int strategy_class_fg_ops_unregister(void *data)
{
	guard(mutex)(&fg_writer_lock);

	if (!rcu_access_pointer(fg_active) || g_stg_fg_class_info.data != data)
		return -ENOENT;
	rcu_assign_pointer(fg_active, NULL);
	synchronize_srcu(&fg_srcu);
	return 0;
}
EXPORT_SYMBOL(strategy_class_fg_ops_unregister);

int strategy_class_fg_ops_is_init_ok(void)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_is_init_ok))
		return -1;

	return strategy_fg_class_ops_no_para(strategy_fg_is_init_ok);
}
EXPORT_SYMBOL(strategy_class_fg_ops_is_init_ok);

int strategy_class_fg_ops_get_rsoc(int *rsoc)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_rsoc))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_rsoc, rsoc);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_rsoc);

int strategy_class_fg_ops_get_soc(void)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_soc))
		return -1;

	return strategy_fg_class_ops_no_para(strategy_fg_get_soc);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_soc);

int strategy_class_fg_ops_get_temperature(int *temp)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_temp))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_temp, temp);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_temperature);

int strategy_class_fg_ops_get_current(int *curr)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_current))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_current,
						   curr);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_current);

int strategy_class_fg_ops_get_voltage(int *volt)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_voltage))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_voltage,
						   volt);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_voltage);

int strategy_class_fg_ops_get_cyclecount(int *cycle)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_cycle))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_cycle,
						   cycle);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_cyclecount);

int strategy_class_fg_get_voltage_mean(int *vol_mean)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_voltage_mean))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_voltage_mean,
						   vol_mean);
}
EXPORT_SYMBOL(strategy_class_fg_get_voltage_mean);

int strategy_class_fg_ops_get_soc_decimal(int *soc_decimal, int *rate)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_soc_decimal_info))
		return -1;

	return g_stg_fg_class_info.ops->strategy_fg_get_soc_decimal_info(
		g_stg_fg_class_info.data, soc_decimal, rate);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_soc_decimal);

bool strategy_class_fg_ops_get_charging_done(void)
{
	if (is_invalid_ops(strategy_fg_get_charging_done))
		return -1;

	return strategy_fg_class_ops_no_para(strategy_fg_get_charging_done);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_charging_done);

int strategy_class_fg_ops_set_charging_done(bool charging_done)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_set_charging_done))
		return -1;

	return strategy_fg_class_ops_with_one_para(
		strategy_fg_set_charging_done, charging_done);
}
EXPORT_SYMBOL(strategy_class_fg_ops_set_charging_done);

int strategy_class_fg_get_model_name(const char **model_name)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_model_name))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_model_name,
						   model_name);
}
EXPORT_SYMBOL(strategy_class_fg_get_model_name);

int strategy_class_fg_set_fastcharge(bool en)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_set_fastcharge))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_set_fastcharge,
						   en);
}
EXPORT_SYMBOL(strategy_class_fg_set_fastcharge);

int strategy_class_fg_get_fastcharge(void)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_fastcharge))
		return -1;

	return strategy_fg_class_ops_no_para(strategy_fg_get_fastcharge);
}
EXPORT_SYMBOL(strategy_class_fg_get_fastcharge);

int strategy_class_fg_get_authentic(bool *authentic)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_authentic))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_authentic,
						   authentic);
}
EXPORT_SYMBOL(strategy_class_fg_get_authentic);

int strategy_class_fg_get_dc(int *dc)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_dc))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_dc, dc);
}
EXPORT_SYMBOL(strategy_class_fg_get_dc);

int strategy_class_fg_get_rm(int *rm)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_rm))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_rm, rm);
}
EXPORT_SYMBOL(strategy_class_fg_get_rm);

int strategy_class_fg_get_fcc(int *fcc)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_fcc))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_fcc, fcc);
}
EXPORT_SYMBOL(strategy_class_fg_get_fcc);

int strategy_class_fg_get_comp_fcc(int *fcc)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_comp_fcc))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_comp_fcc, fcc);
}
EXPORT_SYMBOL(strategy_class_fg_get_comp_fcc);

int strategy_class_fg_get_comp_rm(int *rm)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_comp_rm))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_comp_rm, rm);
}
EXPORT_SYMBOL(strategy_class_fg_get_comp_rm);

int strategy_class_fg_is_chip_ok(void)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_is_chip_ok))
		return -1;

	return strategy_fg_class_ops_no_para(strategy_fg_is_chip_ok);
}
EXPORT_SYMBOL(strategy_class_fg_is_chip_ok);

int strategy_class_fg_get_health(int *health)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_health))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_health,
						   health);
}
EXPORT_SYMBOL(strategy_class_fg_get_health);

int strategy_class_fg_get_first_termination(int *value)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_first_termination))
		return -1;

	return strategy_fg_class_ops_with_one_para(
		strategy_fg_get_first_termination, value);
}
EXPORT_SYMBOL(strategy_class_fg_get_first_termination);

int strategy_class_fg_get_pack_vendor_id(int *vendor_id)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_pack_vendor_id))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_pack_vendor_id, vendor_id);
}
EXPORT_SYMBOL(strategy_class_fg_get_pack_vendor_id);

int strategy_class_fg_dual_is_chip_ok(int index)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_dual_is_chip_ok))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_dual_is_chip_ok, index);
}
EXPORT_SYMBOL(strategy_class_fg_dual_is_chip_ok);

int strategy_class_fg_ops_get_thermal_temperature(int *temp)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_thermal_temperature))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_thermal_temperature, temp);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_thermal_temperature);

int strategy_class_fg_get_soh(int *soh)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_soh))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_soh, soh);
}
EXPORT_SYMBOL(strategy_class_fg_get_soh);

int strategy_class_fg_get_temp_offset_flag(int *flag)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_get_temp_offset_flag))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_get_temp_offset_flag,
						   flag);
}
EXPORT_SYMBOL(strategy_class_fg_get_temp_offset_flag);

static struct platform_driver strategy_fg_class_driver = {
	.driver	= {
		.name = "strategy_fg_class",
	},
};

module_platform_driver(strategy_fg_class_driver);
MODULE_DESCRIPTION("platform fg class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");

int strategy_class_fg_set_allow_new_soc_smooth(int allow)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_set_allow_new_soc_smooth))
		return -1;

	return strategy_fg_class_ops_with_one_para(
		strategy_fg_set_allow_new_soc_smooth, allow);
}
EXPORT_SYMBOL(strategy_class_fg_set_allow_new_soc_smooth);

int strategy_class_fg_set_dynamic_fv(int fv)
{
	CLASS(fg_read, read_lock)();

	if (is_invalid_ops(strategy_fg_set_dynamic_fv))
		return -1;

	return strategy_fg_class_ops_with_one_para(strategy_fg_set_dynamic_fv, fv);
}
EXPORT_SYMBOL(strategy_class_fg_set_dynamic_fv);
