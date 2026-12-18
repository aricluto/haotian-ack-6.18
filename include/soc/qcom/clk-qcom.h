/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_CLK_QCOM_H
#define __SOC_QCOM_CLK_QCOM_H

#include <linux/clk.h>

enum {
	CLKFLAG_RETAIN_PERIPH,
	CLKFLAG_NORETAIN_PERIPH,
	CLKFLAG_RETAIN_MEM,
	CLKFLAG_NORETAIN_MEM,
	CLKFLAG_PERIPH_OFF_SET,
	CLKFLAG_PERIPH_OFF_CLEAR,
};

int qcom_clk_set_flags(struct clk *clk, unsigned long flags);

#endif
