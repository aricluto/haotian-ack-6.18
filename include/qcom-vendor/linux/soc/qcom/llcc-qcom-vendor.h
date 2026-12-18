/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * haotian 6.18 vendor compat: LLCC client staling API used by the SM8750
 * display driver. Implemented in drivers/soc/qcom/llcc-qcom.c.
 */
#ifndef __QCOM_VENDOR_LLCC_QCOM_VENDOR_H
#define __QCOM_VENDOR_LLCC_QCOM_VENDOR_H
#include <linux/soc/qcom/llcc-qcom.h>

enum llcc_staling_mode {
	LLCC_STALING_MODE_CAPACITY,
	LLCC_STALING_MODE_NOTIFY,
	LLCC_STALING_MODE_MAX
};

enum llcc_staling_notify_op {
	LLCC_NOTIFY_STALING_WRITEBACK,
	LLCC_NOTIFY_STALING_NO_WRITEBACK,
	LLCC_NOTIFY_STALING_OPS_MAX
};

struct llcc_staling_mode_params {
	enum llcc_staling_mode staling_mode;
	union {
		struct staling_mode_notify_params {
			u8 staling_distance;
			enum llcc_staling_notify_op op;
		} notify_params;
	};
};

#if IS_ENABLED(CONFIG_QCOM_LLCC)
int llcc_configure_staling_mode(struct llcc_slice_desc *desc,
				struct llcc_staling_mode_params *p);
int llcc_notif_staling_inc_counter(struct llcc_slice_desc *desc);
#else
static inline int llcc_configure_staling_mode(struct llcc_slice_desc *desc,
				struct llcc_staling_mode_params *p)
{
	return -EINVAL;
}
static inline int llcc_notif_staling_inc_counter(struct llcc_slice_desc *desc)
{
	return -EINVAL;
}
#endif

#endif
