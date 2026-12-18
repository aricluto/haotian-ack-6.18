/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_QCOM_GLINK_VENDOR_H
#define __SOC_QCOM_QCOM_GLINK_VENDOR_H

#include <linux/device.h>
#include <linux/types.h>

struct qcom_glink_mem_entry;
struct qcom_glink_spss;
struct device_node;

struct qcom_glink_spss *qcom_glink_spss_register(struct device *parent,
						 struct device_node *node);
void qcom_glink_spss_unregister(struct qcom_glink_spss *glink);
bool qcom_glink_is_wakeup(bool reset);
void qcom_glink_early_ssr_notify(void *data);

struct qcom_glink_mem_entry *
qcom_glink_mem_entry_init(struct device *dev, void *va, dma_addr_t dma,
			  size_t len, u32 da);
void qcom_glink_mem_entry_free(struct qcom_glink_mem_entry *mem);
void *qcom_glink_prepare_da_for_cpu(u64 da, size_t len);

#endif
