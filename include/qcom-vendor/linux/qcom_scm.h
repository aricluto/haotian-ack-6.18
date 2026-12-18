/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/firmware/qcom/qcom_scm.h>

/* haotian 6.18 vendor compat: SDE memory protection SCM call */
int qcom_scm_mem_protect_sd_ctrl(u32 devid, phys_addr_t mem_addr,
				u64 mem_size, u32 vmid);
