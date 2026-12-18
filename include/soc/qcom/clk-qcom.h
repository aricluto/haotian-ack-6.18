/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_CLK_QCOM_H
#define __SOC_QCOM_CLK_QCOM_H

#include <linux/clk.h>
#include <soc/qcom/crm.h>

enum {
	CLKFLAG_RETAIN_PERIPH,
	CLKFLAG_NORETAIN_PERIPH,
	CLKFLAG_RETAIN_MEM,
	CLKFLAG_NORETAIN_MEM,
	CLKFLAG_PERIPH_OFF_SET,
	CLKFLAG_PERIPH_OFF_CLEAR,
};

int qcom_clk_set_flags(struct clk *clk, unsigned long flags);
int qcom_clk_crm_set_rate(struct clk *clk,
			  enum crm_drv_type client_type, u32 client_idx,
			  u32 pwr_st, unsigned long rate);
int qcom_clk_crmb_set_rate(struct clk *clk,
			   enum crm_drv_type client_type, u32 client_idx,
			   u32 resource_idx, u32 pwr_st, u32 ab_rate, u32 ib_rate);

int qcom_clk_get_voltage(struct clk *clk, unsigned long rate);

#endif
