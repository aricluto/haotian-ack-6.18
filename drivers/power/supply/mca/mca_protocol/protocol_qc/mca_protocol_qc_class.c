// SPDX-License-Identifier: GPL-2.0
/*
 * mca_protocol_qc_class.c
 *
 * mca qc protocol class driver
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
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/srcu.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_log.h>
#include <mca/protocol/protocol_qc_class.h>

#include "mca_qc_lifecycle.h"
#include "../mca_protocol_lifecycle.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "protocol_qc_class"
#endif

#define protocol_class_qc_invalid_ops(temp, name) (!temp || !temp->ops || !temp->ops->name)

struct protocol_class_qc_ops_data {
	void *data;
	struct protocol_class_qc_ops *ops;
};

static unsigned int g_cur_port;
static DEFINE_MUTEX(qc_ops_lock);
DEFINE_STATIC_SRCU(qc_ops_srcu);
static struct protocol_class_qc_ops_data g_protocol_qc_data[TYPEC_PORT_MAX][2];
static struct protocol_class_qc_ops_data __rcu *qc_active[TYPEC_PORT_MAX];
static unsigned int qc_bank[TYPEC_PORT_MAX];

int protocol_class_qc_register_ops(unsigned int port_num,
				   struct protocol_class_qc_ops *ops, void *data)
{
	struct protocol_class_qc_ops_data *next;
	unsigned int bank;

	if (port_num >= TYPEC_PORT_MAX || !ops)
		return -1;

	mutex_lock(&qc_ops_lock);
	bank = qc_bank[port_num] ^ 1;
	next = &g_protocol_qc_data[port_num][bank];
	next->ops = ops;
	next->data = data;
	rcu_assign_pointer(qc_active[port_num], next);
	qc_bank[port_num] = bank;
	synchronize_srcu(&qc_ops_srcu);
	mutex_unlock(&qc_ops_lock);
	return 0;
}
EXPORT_SYMBOL(protocol_class_qc_register_ops);

int protocol_class_qc_unregister_ops(unsigned int port_num,
				     struct protocol_class_qc_ops *ops, void *data)
{
	struct protocol_class_qc_ops_data *old;
	int ret = 0;

	if (port_num >= TYPEC_PORT_MAX)
		return -EINVAL;

	mutex_lock(&qc_ops_lock);
	old = rcu_dereference_protected(qc_active[port_num],
					lockdep_is_held(&qc_ops_lock));
	if (!old || old->ops != ops || old->data != data) {
		ret = -ENOENT;
		goto out;
	}
	rcu_assign_pointer(qc_active[port_num], NULL);
	synchronize_srcu(&qc_ops_srcu);
out:
	mutex_unlock(&qc_ops_lock);
	return ret;
}
EXPORT_SYMBOL(protocol_class_qc_unregister_ops);

/* Caller keeps qc_ops_srcu held until its callback returns. */
static struct protocol_class_qc_ops_data *
protocol_class_qc_get_ops_data(unsigned int port_num)
{
	if (port_num >= TYPEC_PORT_MAX)
		return NULL;

	return srcu_dereference(qc_active[port_num], &qc_ops_srcu);
}

int protocol_class_qc3_check_class_type(unsigned int port_num, int *type)
{
	struct protocol_class_qc_ops_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&qc_ops_srcu);
	temp_data = protocol_class_qc_get_ops_data(port_num);
	if (!protocol_class_qc_invalid_ops(temp_data, protocol_qc3_check_class_type))
		ret = temp_data->ops->protocol_qc3_check_class_type(type, temp_data->data);
	srcu_read_unlock(&qc_ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(protocol_class_qc3_check_class_type);

int protocol_class_qc_get_qc_type(unsigned int port_num, int *type)
{
	struct protocol_class_qc_ops_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&qc_ops_srcu);
	temp_data = protocol_class_qc_get_ops_data(port_num);
	if (!protocol_class_qc_invalid_ops(temp_data, protocol_qc_get_qc_type))
		ret = temp_data->ops->protocol_qc_get_qc_type(type, temp_data->data);
	srcu_read_unlock(&qc_ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(protocol_class_qc_get_qc_type);

int protocol_class_qc_set_volt(unsigned int port_num, int volt)
{
	struct protocol_class_qc_ops_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&qc_ops_srcu);
	temp_data = protocol_class_qc_get_ops_data(port_num);
	if (!protocol_class_qc_invalid_ops(temp_data, protocol_qc_set_volt))
		ret = temp_data->ops->protocol_qc_set_volt(temp_data->data, volt);
	srcu_read_unlock(&qc_ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(protocol_class_qc_set_volt);

int protocol_class_qc_set_volt_cmd(unsigned int port_num, int hvdcp_cmd)
{
	struct protocol_class_qc_ops_data *temp_data;
	int idx, ret = -1;

	idx = srcu_read_lock(&qc_ops_srcu);
	temp_data = protocol_class_qc_get_ops_data(port_num);
	if (!protocol_class_qc_invalid_ops(temp_data, protocol_qc_set_volt_cmd))
		ret = temp_data->ops->protocol_qc_set_volt_cmd(temp_data->data, hvdcp_cmd);
	srcu_read_unlock(&qc_ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(protocol_class_qc_set_volt_cmd);

static int protocol_class_qc_get_adapter_type(void *data, int *type)
{
	return protocol_class_qc_get_qc_type(g_cur_port, type);
}

static int protocol_class_qc_set_volt_and_curr(void *data, int volt, int curr)
{
	return protocol_class_qc_set_volt(g_cur_port, volt);
}

struct adapter_protocol_class_ops g_protocol_qc_ops = {
	.get_adapter_type = protocol_class_qc_get_adapter_type,
	.set_adapter_volt_and_curr = protocol_class_qc_set_volt_and_curr,
};

static int protocol_qc_class_probe(struct platform_device *pdev)
{
	int ret;

	ret = protocol_class_register_ops(ADAPTER_PROTOCOL_QC, &g_protocol_qc_ops, NULL);
	if (ret)
		return ret;

	g_cur_port = TYPEC_PORT_0;

	return ret;
}

static void protocol_qc_class_remove(struct platform_device *pdev)
{
	protocol_class_unregister_ops(ADAPTER_PROTOCOL_QC, &g_protocol_qc_ops,
				      NULL);
}

static void protocol_qc_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{.compatible = "mca,protocol_qc"},
	{},
};

static struct platform_driver protocol_qc_class_driver = {
	.driver	= {
		.name = "protocol_qc_class",
		.owner = THIS_MODULE,
		.of_match_table = match_table,
	},
	.probe = protocol_qc_class_probe,
	.remove = protocol_qc_class_remove,
	.shutdown = protocol_qc_class_shutdown,
};

static int __init protocol_qc_class_init(void)
{
	return platform_driver_register(&protocol_qc_class_driver);
}
module_init(protocol_qc_class_init);

static void __exit protocol_qc_class_exit(void)
{
	platform_driver_unregister(&protocol_qc_class_driver);
}
module_exit(protocol_qc_class_exit);

MODULE_DESCRIPTION("protocol qc class");
MODULE_AUTHOR("muxinyi1@xiaomi.com");
MODULE_LICENSE("GPL v2");
