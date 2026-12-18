/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * haotian 6.18 vendor compat: 6.6 display OOT uses
 * spmi_pmic_arb_map_address() to resolve qcom,pmic-arb-address.
 * Re-added in drivers/spmi/spmi-pmic-arb.c on the 6.18 driver.
 */
#ifndef __QCOM_VENDOR_SPMI_PMIC_ARB_H
#define __QCOM_VENDOR_SPMI_PMIC_ARB_H

#include <linux/device.h>
#include <linux/ioport.h>
#include <linux/types.h>

#if IS_ENABLED(CONFIG_SPMI_MSM_PMIC_ARB)
int spmi_pmic_arb_map_address(const struct device *dev, u32 spmi_address,
			      struct resource *res_out);
#else
static inline int spmi_pmic_arb_map_address(const struct device *dev,
				u32 spmi_address, struct resource *res_out)
{
	return -ENODEV;
}
#endif

#endif
