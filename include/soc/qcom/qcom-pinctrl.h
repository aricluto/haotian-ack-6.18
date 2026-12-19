/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_QCOM_PINCTRL_H
#define __SOC_QCOM_QCOM_PINCTRL_H
#include <linux/types.h>
int msm_qup_write(u32 mode, u32 val);
int msm_qup_read(unsigned int mode);
int msm_spare_write(int spare_reg, u32 val);
int msm_spare_read(int spare_reg);
int msm_gpio_mpm_wake_set(unsigned int gpio, bool enable);
bool msm_gpio_get_pin_address(unsigned int gpio_num, struct resource *res);

#endif
