# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src)/include -DCONFIG_QCOM_DCVS=1 -DCONFIG_QCOM_PMU_LIB=1 -DCONFIG_QTI_SCMI_VENDOR_PROTOCOL=1 -Wno-missing-prototypes
obj-m += mist.o
mist-y := mist_dflt.o mist_gflt.o mist_lc.o
