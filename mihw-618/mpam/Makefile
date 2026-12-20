# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src)/include -I$(src)/../../walt-618/include -DCONFIG_SCHED_WALT=1 -DCONFIG_QTI_MPAM=1 -DCONFIG_QTI_MPAM_MSC=1 -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable
obj-m += mpam.o mpam_msc.o mpam_msc_slc.o platform_mpam.o cpu_mpam.o slc_mpam.o
