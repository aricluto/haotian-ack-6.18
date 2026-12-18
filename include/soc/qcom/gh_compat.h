/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_GH_COMPAT_H
#define __SOC_QCOM_GH_COMPAT_H

#include <linux/types.h>

typedef u32 gh_memparcel_handle_t;
struct gh_acl_desc;
struct gh_sgl_desc;

#define GH_RM_TRANS_TYPE_DONATE 0
#define GH_RM_TRANS_TYPE_LEND 1
#define GH_RM_TRANS_TYPE_SHARE 2
#define GH_RM_IPA_RESERVE_NORMAL BIT(2)

#endif
