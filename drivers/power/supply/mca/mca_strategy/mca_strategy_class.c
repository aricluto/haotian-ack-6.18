// SPDX-License-Identifier: GPL-2.0
/*
 *mca_strategy_class.c
 *
 * mca strategy class driver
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
#include <linux/stat.h>
#include <linux/init.h>
#include <linux/ctype.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/kernel.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/mutex.h>
#include <linux/srcu.h>
#include <mca/strategy/strategy_class.h>

struct mca_strategy_func_data {
	mca_strategy_func func;
	mca_strategy_get_status get_func;
	mca_strategy_set_config set_config;
	void *data;
};

/* Writers reuse the inactive bank only after all old readers have exited. */
static struct mca_strategy_func_data g_mca_stg_func[STRATEGY_FUNC_TYPE_MAX][2];
static struct mca_strategy_func_data __rcu *g_mca_stg_active[STRATEGY_FUNC_TYPE_MAX];
static unsigned int g_mca_stg_bank[STRATEGY_FUNC_TYPE_MAX];
static DEFINE_MUTEX(mca_strategy_writer_lock);
DEFINE_STATIC_SRCU(mca_strategy_srcu);

static struct mca_strategy_func_data *mca_strategy_get_func_data(unsigned int type)
{
	if (type >= STRATEGY_FUNC_TYPE_MAX)
		return NULL;

	return srcu_dereference(g_mca_stg_active[type], &mca_strategy_srcu);
}

int mca_strategy_func_get_status(int type, int status, void *value)
{
	struct mca_strategy_func_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&mca_strategy_srcu);
	temp_data = mca_strategy_get_func_data(type);
	if (temp_data && temp_data->get_func)
		ret = temp_data->get_func(status, value, temp_data->data);
	srcu_read_unlock(&mca_strategy_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(mca_strategy_func_get_status);

bool mca_strategy_is_support_pps_100w(void)
{
	int support = 0;

	if (mca_strategy_func_get_status(STRATEGY_FUNC_TYPE_BUCK_CHARGE,
					 STRATEGY_STATUS_TYPE_SUPPORT_PPS_100W,
					 &support))
		return false;
	return support == 1;
}
EXPORT_SYMBOL(mca_strategy_is_support_pps_100w);

int mca_strategy_func_process(unsigned int type, int event, int value)
{
	struct mca_strategy_func_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&mca_strategy_srcu);
	temp_data = mca_strategy_get_func_data(type);
	if (temp_data && temp_data->func)
		ret = temp_data->func(event, value, temp_data->data);
	srcu_read_unlock(&mca_strategy_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(mca_strategy_func_process);

int mca_strategy_func_set_config(int type, int conifg, int value)
{
	struct mca_strategy_func_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&mca_strategy_srcu);
	temp_data = mca_strategy_get_func_data(type);
	if (temp_data && temp_data->set_config)
		ret = temp_data->set_config(conifg, value, temp_data->data);
	srcu_read_unlock(&mca_strategy_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(mca_strategy_func_set_config);

int mca_strategy_ops_register(unsigned int type, mca_strategy_func func,
	mca_strategy_get_status get_func, mca_strategy_set_config set_config, void *data)
{
	struct mca_strategy_func_data *next;
	unsigned int bank;

	if (type >= STRATEGY_FUNC_TYPE_MAX)
		return -1;

	mutex_lock(&mca_strategy_writer_lock);
	bank = g_mca_stg_bank[type] ^ 1;
	next = &g_mca_stg_func[type][bank];
	next->func = func;
	next->get_func = get_func;
	next->set_config = set_config;
	next->data = data;
	rcu_assign_pointer(g_mca_stg_active[type], next);
	g_mca_stg_bank[type] = bank;
	/* A subsequent registration must not overwrite a bank still in use. */
	synchronize_srcu(&mca_strategy_srcu);
	mutex_unlock(&mca_strategy_writer_lock);
	return 0;
}
EXPORT_SYMBOL(mca_strategy_ops_register);

int mca_strategy_ops_unregister(unsigned int type, void *data)
{
	struct mca_strategy_func_data *old;
	int ret = 0;

	if (type >= STRATEGY_FUNC_TYPE_MAX)
		return -EINVAL;

	mutex_lock(&mca_strategy_writer_lock);
	old = rcu_dereference_protected(g_mca_stg_active[type],
					lockdep_is_held(&mca_strategy_writer_lock));
	if (!old) {
		ret = -ENOENT;
		goto out;
	}
	if (old->data != data) {
		ret = -EINVAL;
		goto out;
	}

	rcu_assign_pointer(g_mca_stg_active[type], NULL);
	/* The caller may release its private data only after this returns. */
	synchronize_srcu(&mca_strategy_srcu);
out:
	mutex_unlock(&mca_strategy_writer_lock);
	return ret;
}
EXPORT_SYMBOL(mca_strategy_ops_unregister);


static struct platform_driver mca_strategy_class_driver = {
	.driver	= {
		.name = "mca_strategy_class",
	},
};


module_platform_driver(mca_strategy_class_driver);


MODULE_DESCRIPTION("mca strategy class");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_LICENSE("GPL v2");

